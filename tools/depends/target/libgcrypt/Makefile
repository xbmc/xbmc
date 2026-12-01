include ../../Makefile.include LIBGCRYPT-VERSION ../../download-files.include
DEPS = ../../Makefile.include Makefile LIBGCRYPT-VERSION ../../download-files.include \
                                  01-darwin-arm64-cfi_endproc.patch

ifeq ($(findstring apple-darwin, $(HOST)), apple-darwin)
  # required to fix asm link failure due C_SYMBOL_NAME macro not prepending _ to exported symbol
  # exported symbols only have s single _ instead of double __
  #   Undefined symbols for architecture x86_64:
  #   "__gcry_mpih_add_n", referenced from:
  CONFIGURE_FLAGS+= ac_cv_sys_symbol_underscore=yes
  ifeq ($(OS), darwin_embedded)
    # explicitly disable getentropy for ios/tvos as AC_CHECK_FUNCS(getentropy) incorrectly
    # succeeds as of libgcrypt 1.9.4
    CONFIGURE_FLAGS+= ac_cv_func_getentropy=no
  endif
endif

ifeq ($(OS),wasm)
  # Emscripten exposes <sys/random.h> with GRND_RANDOM, which makes libgcrypt's
  # rndgetentropy backend compile a getrandom() reference even though that symbol
  # is not provided at link time. Keep using getentropy() without the getrandom()
  # FIPS-only branch by hiding sys/random.h from configure.
  CONFIGURE_FLAGS+= ac_cv_header_sys_random_h=no
endif

# Disable random jitter entropy due to failure on multiple platform/arches
# ./jitterentropy-base.c:58:3: error: "The CPU Jitter random number generator must not be compiled with optimizations. 
#                                       See documentation. Use the compiler switch -O0 for compiling jitterentropy.c."
CONFIGURE_FLAGS+= --disable-jent-support

export GPG_ERROR_CONFIG=$(PREFIX)/bin/gpg-error-config

# configuration settings
CONFIGURE=cp -f $(CONFIG_SUB) $(CONFIG_GUESS) .; \
          ./configure --prefix=$(PREFIX) --disable-doc --disable-shared $(CONFIGURE_FLAGS)

LIBDYLIB=$(PLATFORM)/src/.libs/$(BYPRODUCT)

all: .installed-$(PLATFORM)

.configured-$(PLATFORM): $(DEPS) | $(TARBALLS_LOCATION)/$(ARCHIVE).$(HASH_TYPE)
	rm -rf $(PLATFORM)/*; mkdir -p $(PLATFORM)
	cd $(PLATFORM); $(ARCHIVE_TOOL) $(ARCHIVE_TOOL_FLAGS) $(TARBALLS_LOCATION)/$(ARCHIVE)
ifeq ($(findstring apple-darwin, $(HOST)), apple-darwin)
	cd $(PLATFORM); patch -p1 -i ../01-darwin-arm64-cfi_endproc.patch
endif
	# do not build the tests or docs
	sed $(SED_FLAG) -e "s|\$$(doc) tests||" "$(PLATFORM)/Makefile.am"
	cd $(PLATFORM); $(AUTORECONF) -vif
	cd $(PLATFORM); $(CONFIGURE)
	touch $@

$(LIBDYLIB): .configured-$(PLATFORM)
	$(MAKE) -C $(PLATFORM)

.installed-$(PLATFORM): $(LIBDYLIB)
	$(MAKE) -C $(PLATFORM) install
	touch $@

clean:
	$(MAKE) -C $(PLATFORM) clean
	rm -f .installed-$(PLATFORM) .configured-$(PLATFORM)

distclean::
	rm -rf $(PLATFORM) .installed-$(PLATFORM) .configured-$(PLATFORM)
