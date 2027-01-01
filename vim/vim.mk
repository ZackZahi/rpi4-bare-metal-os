# vim.mk - Gets and builds vim, the editor. The main Makefile includes this.
#
# Like the C library (libc/libc.mk): the source isn't in this repository. The first `make`
# downloads it, checks that it is the right file, and builds it in vim/build, which `make clean`
# leaves there. What belongs to this OS is:
#   port/           Files that vim's own configure script and Makefile would make
#   patches/        Changes in vim's source
#   vimrc           Settings
#   runtime.txt     Which of vim's own files, such as the help, go in programs.tar

VIM_VERSION = 9.2.1646
VIM_SHA256 = 17a6054b766d0ccc4ae20277ec2b55575e21a366b46446ee7397f99375bf86c7
VIM_URL = https://github.com/vim/vim/archive/refs/tags/v$(VIM_VERSION).tar.gz

VIM_BUILD = vim/build
VIM_TAR = vim/vim-$(VIM_VERSION).tar.gz
VIM_SRC = $(VIM_BUILD)/vim-$(VIM_VERSION)
VIM_READY = $(VIM_BUILD)/source-ready
VIM_ELF = $(VIM_BUILD)/vim.elf
VIM_FILES = $(VIM_BUILD)/files

VIM_PARTS = auto/pathdef \
    alloc arabic arglist autocmd beval blob blowfish buffer bufwrite change charset \
    cindent clientserver clipboard cmdexpand cmdhist crypt crypt_zip debugger dict diff \
    digraph drawline drawscreen edit eval evalbuffer evalfunc evalvars evalwindow \
    ex_cmds ex_cmds2 ex_docmd ex_eval ex_getln fileio filepath findfile float fold \
    fuzzy gc getchar gui_xim if_cscope hardcopy hardcopy_postscript hashtab help highlight indent \
    insexpand json linematch list locale logfile main map mark match mbyte memfile \
    memline menu message misc1 misc2 mouse move normal ops option optionstr os_unix \
    popupmenu popupwin profiler quickfix regexp register screen scriptfile search \
    session sha256 sign spell spellfile spellsuggest strings syntax tabpanel tag term rpi4os_termlib \
    testing textformat textobject textprop time tuple typval ui undo usercmd userfunc \
    version vim9class vim9cmds vim9compile vim9execute vim9expr vim9generics vim9instr \
    vim9script vim9type viminfo window xdiff/xdiffi xdiff/xemit xdiff/xhistogram \
    xdiff/xpatience xdiff/xprepare xdiff/xutils

VIM_OBJS = $(VIM_PARTS:%=$(VIM_BUILD)/obj/%.o)
VIM_PORT = $(shell find vim/port vim/patches -type f)

vim: $(VIM_ELF) $(VIM_FILES)/vimrc

# To another name first, so that a download that was cut off isn't used
$(VIM_TAR):
	@echo "Downloading $(VIM_URL)"
	@curl -fL --retry 3 -o $@.part $(VIM_URL) || \
		{ echo "That failed. 'make VIM=no' builds everything else"; exit 1; }
	@python3 -c 'import hashlib, sys; \
		sys.exit(hashlib.sha256(open(sys.argv[1], "rb").read()).hexdigest() != sys.argv[2])' \
		$@.part $(VIM_SHA256) || { echo "$@.part is not the file that it should be"; exit 1; }
	mv $@.part $@

# Without the tests, which are half of it
$(VIM_READY): $(VIM_TAR) $(VIM_PORT) vim/vim.mk
	rm -rf $(VIM_BUILD)
	mkdir -p $(VIM_BUILD)/obj/auto $(VIM_BUILD)/obj/xdiff
	tar -xzf $(VIM_TAR) -C $(VIM_BUILD) --exclude '*/testdir' --exclude '*/libvterm'
	for p in vim/patches/*.patch; do patch -s -p1 -d $(VIM_SRC) < $$p || exit 1; done
	cp -R vim/port/. $(VIM_SRC)/src/
	touch $@

# Warnings are vim's own business, except for functions that it uses without knowing them
$(VIM_OBJS): $(VIM_BUILD)/obj/%.o: $(VIM_READY) $(LIBC) tools/rpi4os-cc
	@echo "vim: $*.c"
	@cd $(VIM_SRC)/src && ARMGNU=$(ARMGNU) $(CURDIR)/tools/rpi4os-cc -c -O2 -w -Werror=implicit-function-declaration \
		-I. -Iproto -DHAVE_CONFIG_H $*.c -o $(CURDIR)/$@

# Regular expressions and scripts call themselves a lot, so it has a bigger stack
$(VIM_ELF): $(VIM_OBJS) libc/program.ld
	ARMGNU=$(ARMGNU) tools/rpi4os-cc -Wl,-z,stack-size=4194304 $(VIM_OBJS) -o $@

$(VIM_FILES)/vimrc: $(VIM_READY) vim/vimrc vim/runtime.txt vim/copy_runtime.py
	python3 vim/copy_runtime.py $(VIM_SRC)/runtime vim/runtime.txt $(VIM_FILES)/vim92
	cp $(VIM_SRC)/LICENSE $(VIM_FILES)/vim92/
	cp vim/vimrc $@

clean-vim:
	rm -rf $(VIM_BUILD)

.PHONY: vim clean-vim
