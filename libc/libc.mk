# libc.mk - Gets and builds the C library, musl. The main Makefile includes this.
#
# The source isn't in this repository. The first `make` downloads it and checks that it is the
# right file. After that, the library is in libc/build, and `make clean` leaves it there.

MUSL_VERSION = 1.2.6
MUSL_SHA256 = d585fd3b613c66151fc3249e8ed44f77020cb5e6c1e635a616d3f9f82460512a
MUSL_URL = https://musl.libc.org/releases/musl-$(MUSL_VERSION).tar.gz

LIBC_BUILD = libc/build
LIBC = $(LIBC_BUILD)/lib/libc.a
MUSL_TAR = libc/musl-$(MUSL_VERSION).tar.gz
MUSL_SRC = $(LIBC_BUILD)/musl-$(MUSL_VERSION)

LIBC_PATCHES = $(wildcard libc/patches/*.patch)
LIBC_PORT = $(shell find libc/port -type f)
JOBS = $(shell getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)

libc: $(LIBC)

# To another name first, so that a download that was cut off isn't used
$(MUSL_TAR):
	@echo "Downloading $(MUSL_URL)"
	@curl -fL --retry 3 -o $@.part $(MUSL_URL) || \
		{ echo "That failed. 'make C_LIBRARY=no' builds everything else"; exit 1; }
	@python3 -c 'import hashlib, sys; \
		sys.exit(hashlib.sha256(open(sys.argv[1], "rb").read()).hexdigest() != sys.argv[2])' \
		$@.part $(MUSL_SHA256) || { echo "$@.part is not the file that it should be"; exit 1; }
	mv $@.part $@

# What is in libc/port goes over musl's own files, and adds src/rpi4os
$(LIBC): $(MUSL_TAR) $(LIBC_PATCHES) $(LIBC_PORT) include/syscall.h libc/libc.mk
	rm -rf $(LIBC_BUILD)
	mkdir -p $(LIBC_BUILD)
	tar -xzf $(MUSL_TAR) -C $(LIBC_BUILD)
	for p in $(LIBC_PATCHES); do patch -s -p1 -d $(MUSL_SRC) < $$p || exit 1; done
	cp -R libc/port/. $(MUSL_SRC)/
	cp include/syscall.h $(MUSL_SRC)/include/rpi4os_calls.h
	cd $(MUSL_SRC) && ./configure --target=aarch64 --disable-shared --disable-gcc-wrapper \
		--prefix="$(CURDIR)/$(LIBC_BUILD)" --syslibdir="$(CURDIR)/$(LIBC_BUILD)/lib" \
		CROSS_COMPILE=$(ARMGNU)- CC=$(ARMGNU)-gcc \
		CFLAGS="-O2 -mcpu=cortex-a72 -mno-outline-atomics -fno-pie -Wno-return-local-addr" > configure.log
	+$(MAKE) -s -C $(MUSL_SRC) -j$(JOBS) install

clean-libc:
	rm -rf $(LIBC_BUILD)

.PHONY: libc clean-libc
