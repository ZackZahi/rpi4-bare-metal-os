# lwip.mk - Gets and builds the network library, lwIP. The main Makefile includes this.
#
# lwIP does what every system on the internet has to do in the same way: IP, TCP, UDP, and getting an
# address. It becomes a part of the kernel. Like the C library (libc/libc.mk), the source isn't in
# this repository. The first `make` downloads it, checks that it is the right file, and builds it in
# net/build, which `make clean` leaves there. What belongs to this OS is:
#   port/           Which parts of lwIP we want (lwipopts.h), and what it needs from us
#   patches/        Changes in lwIP's source
#   src/drivers/net.c and socket.c, which use it

LWIP_VERSION = 2.2.1
LWIP_SHA256 = ce0b7461c0ad9602c376f0bf07c5eb7253b48c7bf66f011c6bf3e2a96731c539
LWIP_NAME = STABLE-$(subst .,_,$(LWIP_VERSION))_RELEASE
LWIP_URL = https://github.com/lwip-tcpip/lwip/archive/refs/tags/$(LWIP_NAME).tar.gz

LWIP_BUILD = net/build
LWIP_TAR = net/lwip-$(LWIP_VERSION).tar.gz
LWIP_SRC = $(LWIP_BUILD)/lwip-$(LWIP_NAME)/src
LWIP_READY = $(LWIP_BUILD)/source-ready
LWIP_PATCHES = $(wildcard net/patches/*.patch)
LWIP_PORT = $(shell find net/port -type f)
LWIP_INCLUDES = -Inet/port -I$(LWIP_SRC)/include

LWIP_PARTS = core/def core/dns core/inet_chksum core/init core/ip core/mem core/memp core/netif \
    core/pbuf core/raw core/tcp core/tcp_in core/tcp_out core/timeouts core/udp \
    core/ipv4/dhcp core/ipv4/etharp core/ipv4/icmp core/ipv4/ip4 core/ipv4/ip4_addr \
    core/ipv4/ip4_frag netif/ethernet
# The kernel's own files that use lwIP
NET_OBJS = $(BUILD_DIR)/net.o $(BUILD_DIR)/socket.o
LWIP_OBJS = $(LWIP_PARTS:%=$(LWIP_BUILD)/obj/%.o)

# To another name first, so that a download that was cut off isn't used
$(LWIP_TAR):
	@echo "Downloading $(LWIP_URL)"
	@curl -fL --retry 3 -o $@.part $(LWIP_URL) || \
		{ echo "That failed. 'make NETWORK=no' builds everything else"; exit 1; }
	@python3 -c 'import hashlib, sys; \
		sys.exit(hashlib.sha256(open(sys.argv[1], "rb").read()).hexdigest() != sys.argv[2])' \
		$@.part $(LWIP_SHA256) || { echo "$@.part is not the file that it should be"; exit 1; }
	mv $@.part $@

$(LWIP_READY): $(LWIP_TAR) $(LWIP_PATCHES) net/lwip.mk
	rm -rf $(LWIP_BUILD)
	mkdir -p $(LWIP_BUILD)
	tar -xzf $(LWIP_TAR) -C $(LWIP_BUILD)
	for p in $(LWIP_PATCHES); do patch -s -p2 -d $(LWIP_SRC) < $$p || exit 1; done
	touch $@

$(LWIP_OBJS): $(LWIP_BUILD)/obj/%.o: $(LWIP_READY) $(LWIP_PORT)
	@echo "lwip: $*.c"
	@mkdir -p $(@D)
	@$(ARMGNU)-gcc $(KERNEL_CFLAGS) $(LWIP_INCLUDES) -c $(LWIP_SRC)/$*.c -o $@

clean-net:
	rm -rf $(LWIP_BUILD)

.PHONY: clean-net
