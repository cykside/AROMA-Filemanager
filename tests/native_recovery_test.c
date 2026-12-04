/* Tests run natively and as static Android executables under QEMU. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/select.h>
#include "minzip/Zip.h"
#include "minzip/safe_iop.h"
#include <limits.h>
#include <stdint.h>
#include "aroma_pty.h"

#define CHECK(test) do { if (!(test)) { \
  fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #test); return 1; \
} } while (0)

int main(int argc, char **argv) {
  ZipArchive archive;
  const ZipEntry *entry;
  char path[1024], data[8192];
  const char *names[] = {"stored.txt", "deflated.txt", "empty.txt"};
  size_t i;
  CHECK(argc == 2);
  int sum = 0;
  CHECK(safe_add(&sum, 20, 22) && sum == 42);
  CHECK(!safe_add(&sum, INT_MAX, 1));
  CHECK(!safe_add(&sum, INT_MIN, -1));
  uint32_t unsigned_sum = 0;
  CHECK(!safe_add(&unsigned_sum, UINT32_MAX, (uint32_t)1));
  puts("PASS checked integer arithmetic boundaries");
  snprintf(path, sizeof(path), "%s/valid.zip", argv[1]);
  CHECK(mzOpenZipArchive(path, &archive) == 0);
  CHECK(mzZipEntryCount(&archive) == 3);
  CHECK(mzFindZipEntry(&archive, "missing") == NULL);
  CHECK(mzGetZipEntryAt(&archive, 3) == NULL);
  for (i = 0; i < 3; ++i) {
    entry = mzFindZipEntry(&archive, names[i]);
    CHECK(entry != NULL);
    CHECK(mzIsZipEntryIntact(&archive, entry));
    memset(data, 0, sizeof(data));
    CHECK(mzReadZipEntry(&archive, entry, data, sizeof(data)));
    if (i < 2) CHECK(strcmp(data, "recovery-test\n") == 0);
    else CHECK(data[0] == 0);
  }
  entry = mzFindZipEntry(&archive, "deflated.txt");
  CHECK(!mzReadZipEntry(&archive, entry, data, 1));
  snprintf(path, sizeof(path), "%s/extracted.txt", argv[1]);
  int fd = open(path, O_CREAT | O_TRUNC | O_RDWR, 0600);
  CHECK(fd >= 0);
  CHECK(mzExtractZipEntryToFile(&archive, entry, fd));
  CHECK(lseek(fd, 0, SEEK_SET) == 0);
  memset(data, 0, sizeof(data));
  CHECK(read(fd, data, sizeof(data)) == 14);
  CHECK(strcmp(data, "recovery-test\n") == 0);
  close(fd);
  unlink(path);
  mzCloseZipArchive(&archive);
  snprintf(path, sizeof(path), "%s/corrupt-crc.zip", argv[1]);
  CHECK(mzOpenZipArchive(path, &archive) == 0);
  entry = mzFindZipEntry(&archive, "stored.txt");
  CHECK(entry != NULL);
  CHECK(!mzIsZipEntryIntact(&archive, entry));
  mzCloseZipArchive(&archive);
  const char *bad[] = {"truncated.zip", "garbage.zip", "missing.zip"};
  for (i = 0; i < 3; ++i) {
    snprintf(path, sizeof(path), "%s/%s", argv[1], bad[i]);
    CHECK(mzOpenZipArchive(path, &archive) != 0);
  }
  puts("PASS archive: stored/deflated/empty, CRC, buffer limits, extraction, invalid input");
  /* A real PTY requires devpts. QEMU chroot intentionally has no device nodes;
   * there we verify failure is handled instead of touching host /dev. */
  int master = -1, slave = -1;
  int result = aroma_openpty(&master, &slave, NULL, NULL, NULL);
  if (access("/dev/ptmx", F_OK) != 0) {
    CHECK(result == -1);
    puts("PASS pty: missing device handled");
  } else {
    CHECK(result == 0);
    CHECK(write(slave, "pty-test", 8) == 8);
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(master, &fds);
    struct timeval timeout = {2, 0};
    CHECK(select(master + 1, &fds, NULL, NULL, &timeout) == 1);
    memset(data, 0, sizeof(data));
    CHECK(read(master, data, sizeof(data)) == 8);
    CHECK(strcmp(data, "pty-test") == 0);
    close(master);
    close(slave);
    puts("PASS pty: open and data transfer");
  }
  return 0;
}
