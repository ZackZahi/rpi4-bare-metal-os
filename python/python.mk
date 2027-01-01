# python.mk - Gets and builds Python. The main Makefile includes this.
#
# This is CPython, the normal Python. Like vim (vim/vim.mk): the source isn't in this repository.
# The first `make` downloads it, checks that it is the right file, and builds it in python/build,
# which `make clean` leaves there. What belongs to this OS is:
#   port/           Files that Python's own configure script and Makefile would make
#   patches/        Changes in Python's source
#   make_library.py Puts the standard library in a zip file
#
# Part of Python is written in Python, and only Python itself can compile that. So this builds it
# twice. The first one (host) is for the computer that runs `make`. It has just enough to compile
# the standard library. The second one is for the Pi.

PYTHON_VERSION = 3.15.3
PYTHON_SHA256 = bb2fa99ef74684419b75463a854c8c057307dec7751fc27b91efa0a1961b4ed5
PYTHON_URL = https://github.com/python/cpython/archive/refs/tags/v$(PYTHON_VERSION).tar.gz
PYTHON_SHORT = 3.15

# For compressed files. Python also needs it to read its own library.
ZLIB_VERSION = 1.3.2
ZLIB_SHA256 = b99a0b86c0ba9360ec7e78c4f1e43b1cbdf1e6936c8fa0f6835c0cd694a495a1
ZLIB_URL = https://github.com/madler/zlib/archive/refs/tags/v$(ZLIB_VERSION).tar.gz

PYTHON_BUILD = python/build
PYTHON_TAR = python/cpython-$(PYTHON_VERSION).tar.gz
PYTHON_SRC = $(PYTHON_BUILD)/cpython-$(PYTHON_VERSION)
ZLIB_TAR = python/zlib-$(ZLIB_VERSION).tar.gz
ZLIB_SRC = $(PYTHON_BUILD)/zlib-$(ZLIB_VERSION)
PYTHON_READY = $(PYTHON_BUILD)/source-ready
PYTHON_HOST = $(PYTHON_BUILD)/host
PYTHON_HOST_READY = $(PYTHON_BUILD)/host-ready
PYTHON_ELF = $(PYTHON_BUILD)/python.elf
PYTHON_FILES = $(PYTHON_BUILD)/files
PYTHON_ZIP = $(PYTHON_FILES)/python$(subst .,,$(PYTHON_SHORT)).zip

PYTHON_PARSER = $(addprefix Parser/, \
    action_helpers lexer/buffer lexer/lexer lexer/state myreadline parser peg_api pegen \
    pegen_errors string_parser token tokenizer/file_tokenizer tokenizer/helpers \
    tokenizer/readline_tokenizer tokenizer/string_tokenizer tokenizer/utf8_tokenizer)

PYTHON_OBJECTS = $(addprefix Objects/, \
    abstract boolobject bytearrayobject bytes_methods bytesobject call capsule cellobject \
    classobject codeobject complexobject descrobject dictobject enumobject exceptions \
    fileobject floatobject frameobject funcobject genericaliasobject genobject \
    interpolationobject iterobject lazyimportobject listobject longobject memoryobject \
    methodobject moduleobject namespaceobject object obmalloc odictobject picklebufobject \
    rangeobject sentinelobject setobject sliceobject structseq templateobject tupleobject \
    typeobject typevarobject unicode_format unicode_formatter unicode_writer unicodectype \
    unicodeobject unionobject weakrefobject)

PYTHON_PYTHON = $(addprefix Python/, \
    Python-ast Python-tokenize _contextvars _warnings asdl assemble ast ast_preprocess \
    ast_unparse bltinmodule bootstrap_hash brc ceval ceval_gil codecs codegen compile \
    context critical_section crossinterp dtoa dynamic_annotations errors fileutils \
    flowgraph frame frozenmain future gc gc_free_threading gc_gil getargs getcompiler \
    getcopyright getopt getplatform getversion hamt hashtable import importdl index_pool \
    initconfig instruction_sequence instrumentation interpconfig intrinsics jit \
    jit_publish jit_unwind legacy_tracing lock marshal modsupport mysnprintf mystrtoul \
    object_stack optimizer optimizer_analysis optimizer_symbols parking_lot pathconfig \
    perf_jit_trampoline perf_trampoline preconfig pyarena pyctype pyfpe pyhash pylifecycle \
    pymath pystate pystats pystrcmp pystrhex pystrtod pythonrun pytime qsbr \
    remote_debugging slots slots_generated specialize stackrefs structmember suggestions \
    symtable sysmodule thread traceback tracemalloc uniqueid dynload_stub frozen)

# The modules in C. port/Modules/config.c has the list of their names.
PYTHON_MODULES = $(addprefix Modules/, \
    _abc _asynciomodule _bisectmodule _codecsmodule _collectionsmodule _csv \
    _datetimemodule _decimal/_decimal _elementtree _functoolsmodule _heapqmodule \
    _interpchannelsmodule _interpqueuesmodule _interpretersmodule _io/_iomodule \
    _io/bufferedio _io/bytesio _io/fileio _io/iobase _io/stringio _io/textio _json \
    _localemodule _lsprof _opcode _operator _pickle _queuemodule _randommodule _sre/sre \
    _stat _statisticsmodule _struct _suggestions _sysconfig _threadmodule _tracemalloc \
    _typesmodule _typingmodule _weakref _zoneinfo arraymodule atexitmodule binascii \
    blake2module cjkcodecs/_codecs_cn cjkcodecs/_codecs_hk cjkcodecs/_codecs_iso2022 \
    cjkcodecs/_codecs_jp cjkcodecs/_codecs_kr cjkcodecs/_codecs_tw \
    cjkcodecs/multibytecodec cmathmodule config errnomodule faulthandler fcntlmodule \
    gcmodule getbuildinfo getpath grpmodule hmacmodule itertoolsmodule main \
    mathintegermodule mathmodule md5module mmapmodule posixmodule pwdmodule pyexpat \
    resource rotatingtree selectmodule sha1module sha2module sha3module signalmodule \
    socketmodule symtablemodule termios timemodule unicodedata zlibmodule)

# Libraries that come with Python's source: hash functions, XML and decimal numbers
PYTHON_LIBS = $(addprefix Modules/, \
    _hacl/Hacl_HMAC _hacl/Hacl_Hash_Blake2b _hacl/Hacl_Hash_Blake2s _hacl/Hacl_Hash_MD5 \
    _hacl/Hacl_Hash_SHA1 _hacl/Hacl_Hash_SHA2 _hacl/Hacl_Hash_SHA3 \
    _hacl/Hacl_Streaming_HMAC _hacl/Lib_Memzero0 expat/xcs expat/xmlparse expat/xmlrole \
    expat/xmltok _decimal/libmpdec/basearith _decimal/libmpdec/constants \
    _decimal/libmpdec/context _decimal/libmpdec/convolute _decimal/libmpdec/crt \
    _decimal/libmpdec/difradix2 _decimal/libmpdec/fnt _decimal/libmpdec/fourstep \
    _decimal/libmpdec/io _decimal/libmpdec/mpalloc _decimal/libmpdec/mpdecimal \
    _decimal/libmpdec/mpsignal _decimal/libmpdec/numbertheory _decimal/libmpdec/sixstep \
    _decimal/libmpdec/transpose)

PYTHON_ZLIB = adler32 compress crc32 deflate infback inffast inflate inftrees trees uncompr zutil

PYTHON_OBJS = $(PYTHON_PARSER:%=$(PYTHON_BUILD)/obj/%.o) $(PYTHON_OBJECTS:%=$(PYTHON_BUILD)/obj/%.o) \
    $(PYTHON_PYTHON:%=$(PYTHON_BUILD)/obj/%.o) $(PYTHON_MODULES:%=$(PYTHON_BUILD)/obj/%.o) \
    $(PYTHON_LIBS:%=$(PYTHON_BUILD)/obj/%.o) $(PYTHON_BUILD)/obj/Programs/python.o
PYTHON_ZLIB_OBJS = $(PYTHON_ZLIB:%=$(PYTHON_BUILD)/obj/zlib/%.o)
PYTHON_PORT = $(shell find python/port python/patches -type f)

python: $(PYTHON_ELF) $(PYTHON_ZIP)

# To another name first, so that a download that was cut off isn't used
$(PYTHON_TAR) $(ZLIB_TAR): URL = $(if $(filter $(ZLIB_TAR),$@),$(ZLIB_URL),$(PYTHON_URL))
$(PYTHON_TAR) $(ZLIB_TAR): SHA256 = $(if $(filter $(ZLIB_TAR),$@),$(ZLIB_SHA256),$(PYTHON_SHA256))
$(PYTHON_TAR) $(ZLIB_TAR):
	@echo "Downloading $(URL)"
	@curl -fL --retry 3 -o $@.part $(URL) || \
		{ echo "That failed. 'make PYTHON=no' builds everything else"; exit 1; }
	@python3 -c 'import hashlib, sys; \
		sys.exit(hashlib.sha256(open(sys.argv[1], "rb").read()).hexdigest() != sys.argv[2])' \
		$@.part $(SHA256) || { echo "$@.part is not the file that it should be"; exit 1; }
	mv $@.part $@

# Without Python's tests, which are half of it
$(PYTHON_READY): $(PYTHON_TAR) $(ZLIB_TAR) $(PYTHON_PORT) python/python.mk
	rm -rf $(PYTHON_BUILD)
	mkdir -p $(PYTHON_BUILD)
	tar -xzf $(PYTHON_TAR) -C $(PYTHON_BUILD) --exclude '*/Lib/test/*'
	tar -xzf $(ZLIB_TAR) -C $(PYTHON_BUILD)
	for p in python/patches/*.patch; do patch -s -p1 -d $(PYTHON_SRC) < $$p || exit 1; done
	cp -R python/port/Lib/. $(PYTHON_SRC)/Lib/
	cp python/port/Modules/config.c $(PYTHON_SRC)/Modules/
	touch $@

# The one for this computer: only the program, without the modules that it would load. It also makes
# the parts in Python that go in the program itself (Python/frozen_modules).
$(PYTHON_HOST_READY): $(PYTHON_READY)
	@echo "python: building a small Python for this computer first"
	rm -rf $(PYTHON_HOST)
	mkdir -p $(PYTHON_HOST)
	cd $(PYTHON_HOST) && ../cpython-$(PYTHON_VERSION)/configure --without-ensurepip \
		--disable-test-modules > configure.log 2>&1 || { tail -20 configure.log; exit 1; }
	+cd $(PYTHON_HOST) && $(MAKE) -j$(JOBS) OPT="-O1 -DNDEBUG" _bootstrap_python Python/frozen.o \
		> make.log 2>&1 || { tail -20 make.log; exit 1; }
	touch $@

# Warnings are Python's own business, except for functions that it uses without knowing them
PYTHON_CFLAGS = -c -O2 -w -Werror=implicit-function-declaration -std=c11 -DNDEBUG \
    -fno-strict-overflow -fno-strict-aliasing -I$(CURDIR)/python/port -I$(PYTHON_SRC)/Include \
    -I$(PYTHON_SRC)/Include/internal -I$(PYTHON_SRC)/Objects -I$(PYTHON_SRC)/Python \
    -I$(PYTHON_HOST) -I$(PYTHON_HOST)/Python -DPy_BUILD_CORE

PYTHON_PATHS = -DPYTHONPATH='""' -DPREFIX='"/usr"' -DEXEC_PREFIX='"/usr"' -DVPATH='""' \
    -DPLATLIBDIR='"lib"' -DVERSION='"$(PYTHON_SHORT)"'

$(PYTHON_BUILD)/obj/Modules/%.o: PYTHON_MORE = -DPy_BUILD_CORE_BUILTIN -I$(PYTHON_SRC)/Modules/_hacl \
    -I$(PYTHON_SRC)/Modules/_hacl/include -I$(PYTHON_SRC)/Modules/expat \
    -I$(PYTHON_SRC)/Modules/_decimal/libmpdec -DCONFIG_64 -DANSI -DHAVE_UINT128_T -I$(ZLIB_SRC)
$(PYTHON_BUILD)/obj/Modules/getpath.o: PYTHON_CFLAGS += $(PYTHON_PATHS)
$(PYTHON_BUILD)/obj/Python/getplatform.o: PYTHON_MORE = -DPLATFORM='"rpi4os"'
$(PYTHON_BUILD)/obj/Python/sysmodule.o: PYTHON_MORE = -DABIFLAGS='""'

$(PYTHON_OBJS): $(PYTHON_BUILD)/obj/%.o: $(PYTHON_HOST_READY) $(LIBC) tools/rpi4os-cc
	@echo "python: $*.c"
	@mkdir -p $(@D)
	@ARMGNU=$(ARMGNU) tools/rpi4os-cc $(PYTHON_CFLAGS) $(PYTHON_MORE) $(PYTHON_SRC)/$*.c -o $@

$(PYTHON_ZLIB_OBJS): $(PYTHON_BUILD)/obj/zlib/%.o: $(PYTHON_READY) $(LIBC) tools/rpi4os-cc
	@mkdir -p $(@D)
	@ARMGNU=$(ARMGNU) tools/rpi4os-cc -c -O2 -w -DHAVE_UNISTD_H $(ZLIB_SRC)/$*.c -o $@

# Functions that call themselves need a big stack. Python stops them before it is full.
$(PYTHON_ELF): $(PYTHON_OBJS) $(PYTHON_ZLIB_OBJS) libc/program.ld
	@echo "python: $@"
	@ARMGNU=$(ARMGNU) tools/rpi4os-cc -Wl,-z,stack-size=8388608 $(PYTHON_OBJS) $(PYTHON_ZLIB_OBJS) -o $@

$(PYTHON_ZIP): $(PYTHON_HOST_READY) python/make_library.py
	rm -rf $(PYTHON_FILES) $(PYTHON_BUILD)/library
	mkdir -p $(PYTHON_FILES)
	$(PYTHON_HOST)/_bootstrap_python python/make_library.py compile $(PYTHON_SRC)/Lib \
		$(PYTHON_BUILD)/library /usr/lib/$(notdir $(PYTHON_ZIP))
	python3 python/make_library.py zip $(PYTHON_BUILD)/library $@

clean-python:
	rm -rf $(PYTHON_BUILD)

.PHONY: python clean-python
