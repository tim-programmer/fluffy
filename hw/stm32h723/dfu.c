// SPDX-License-Identifier: Apache-2.0
// STM32 AN3156. Only the two fixed AXI SRAM buffers used by probe.S.
#include <libusb.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { IMAGE = 0x24008000, RESULT = 0x24009000 };
static libusb_device_handle* dev;

static void fail(const char* why) {
  fprintf(stderr, "%s\n", why);
  exit(1);
}

static void transfer(int in, uint8_t request, uint16_t block, uint8_t* bytes, uint16_t size) {
  int n = libusb_control_transfer(dev, in ? 0xa1 : 0x21, request, block, 0, bytes, size, 3000);
  if (n != size) {
    fprintf(stderr, "DFU request %u block %u returned %d (expected %u)\n", request, block, n, size);
    exit(1);
  }
}

static void idle(void) {
  transfer(0, 6, 0, NULL, 0);  // DFU_ABORT
}

static void download(uint16_t block, uint8_t* data, uint16_t length) {
  transfer(0, 1, block, data, length);
  for (int i = 0; i < 20; i++) {
    uint8_t s[6];
    transfer(1, 3, 0, s, sizeof s);
    if (s[4] == 10) transfer(0, 4, 0, NULL, 0);  // Clear error, then stop.
    if (s[0] || (s[4] != 4 && s[4] != 5)) {
      fprintf(stderr, "DFU status %u state %u\n", s[0], s[4]);
      exit(1);
    }
    if (s[4] == 5) return;
    unsigned ms = s[1] + 256u * s[2] + 65536u * s[3];
    if (ms > 1000) fail("Unexpected DFU poll time");
    struct timespec delay = {ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&delay, NULL);
  }
  fail("DFU busy");
}

static void address(uint32_t base) {
  if ((base < IMAGE || base > RESULT || (base - IMAGE) % 1024)) fail("Expected probe SRAM");
  uint8_t cmd[] = {0x21, base, base >> 8, base >> 16, base >> 24};
  download(0, cmd, sizeof cmd);
  idle();
}

static void read_ram(uint32_t base, uint8_t* data, uint16_t size) {
  address(base);
  transfer(1, 2, 2, data, size);
  idle();
}

static void store(uint32_t base, uint8_t* data, uint16_t size) {
  uint8_t check[1024];
  if (size > sizeof check) fail("Too large");
  address(base);
  download(2, data, size);
  idle();
  read_ram(base, check, size);
  if (memcmp(data, check, size)) fail("SRAM readback mismatch");
}

static uint32_t word(const uint8_t* p) {
  return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int main(int argc, char** argv) {
  if (argc != 3) fail("usage: dfu SERIAL run|read|batch|results");
  if (libusb_init(NULL)) fail("Cannot initialize USB");
  dev = libusb_open_device_with_vid_pid(NULL, 0x0483, 0xdf11);
  if (!dev) return 2;
  struct libusb_device_descriptor desc;
  unsigned char serial[128] = {0};
  if (libusb_get_device_descriptor(libusb_get_device(dev), &desc) ||
      libusb_get_string_descriptor_ascii(dev, desc.iSerialNumber, serial, sizeof serial) < 1 ||
      strcmp((char*)serial, argv[1]))
    fail("Wrong DFU device");
  if (libusb_claim_interface(dev, 0) || libusb_set_interface_alt_setting(dev, 0, 0))
    fail("Cannot claim DFU interface");
  uint8_t status[6], results[1024] = {0};
  transfer(1, 3, 0, status, sizeof status);
  if (status[0] || status[4] != 2) fail("DFU device is not idle");
  int batch = !strcmp(argv[2], "batch");
  if (!strcmp(argv[2], "run") || batch) {
    uint8_t image[RESULT - IMAGE] = {0};
    FILE* f = fopen(batch ? "build/dfu/batch.bin" : "build/dfu/probe.bin", "rb");
    if (!f) fail("Build the RAM image first");
    size_t n = fread(image, 1, sizeof image, f);
    if (ferror(f) || n < 128 || fgetc(f) != EOF || word(image) != 0x20020000 ||
        word(image + 4) != IMAGE + 0x41)
      fail("Unexpected RAM image or vectors");
    fclose(f);
    store(RESULT, results, batch ? sizeof results : 64);
    for (size_t offset = 0; offset < n; offset += 1024) {
      size_t length = n - offset;
      if (length > 1024) length = 1024;
      store(IMAGE + (uint32_t)offset, image + offset, (uint16_t)((length + 31) & ~31u));
    }
    printf("Verified %zu bytes in AXI SRAM. Starting probe.\n", n);
    address(IMAGE);
    transfer(0, 1, 0, NULL, 0);
    // Some ROMs disconnect before returning the final GETSTATUS packet.
    int rc = libusb_control_transfer(dev, 0xa1, 3, 0, 0, status, sizeof status, 3000);
    if (rc == sizeof status) {
      if (status[0] || status[4] != 7) fail("Check DFU manifestation status");
    } else if (rc != LIBUSB_ERROR_NO_DEVICE) {
      // A disconnect can also truncate the USB transfer. In batch mode
      // collect() still requires the fresh marker in the cleared buffer.
      if (!batch) fail("Missing DFU manifestation status");
      fprintf(stderr, "Final DFU status transfer returned %d. Checking RAM results.\n", rc);
    }
  } else if (!strcmp(argv[2], "read") || !strcmp(argv[2], "results")) {
    int full = !strcmp(argv[2], "results");
    read_ram(RESULT, results, full ? sizeof results : 64);
    uint32_t r[11];
    for (int i = 0; i < 11; ++i) r[i] = word(results + 4 * i);
    if (r[10] != 0x4d37524d) {
      if (word(results + 44) == 0x4d375354) {
        fprintf(stderr, "Incomplete probe marker %08x:", r[10]);
        for (int i = 0; i < 10; ++i) fprintf(stderr, " %08x", r[i]);
        fail("");
      }
      uint8_t vectors[8];
      read_ram(IMAGE, vectors, sizeof vectors);
      if (word(vectors) != 0x20020000 || word(vectors + 4) != IMAGE + 0x41)
        fail("Probe vectors lost across reset");
      fail("Probe still in RAM but no completion marker");
    }
    if (full) {
      if (fwrite(results, 1, sizeof results, stdout) != sizeof results) fail("Write failed");
    } else {
      printf("CPUID=%08x SMUAD=%u UDIV=%u SVC_IPSR=%u restored_r2=%u\n", r[1], r[2], r[3], r[4],
             r[0]);
      printf("DWT empty=%u adds16=%u svc=%u\nCCR=%08x\n", r[5], r[6], r[7], r[9]);
    }
    if (r[8] != 0x20026) fail("Probe failed");
    if (r[9] & 0x30000) fail("Caches enabled, timing cannot be compared");
  } else
    fail("Expected run or read");
  libusb_close(dev);
  libusb_exit(NULL);
}
