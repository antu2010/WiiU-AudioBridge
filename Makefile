# Standalone WiiU-AudioBridge build. SDK consumers link against the local SDK archive.
.PHONY: all module sdk sdk-install examples package host-tests check-env clean

ROOT := $(CURDIR)
DIST := $(ROOT)/dist/sd/wiiu/environments/aroma

# Normal builds are self-contained: nothing is copied into /opt/devkitpro.
all: module sdk examples

module:
	$(MAKE) -C module

sdk:
	$(MAKE) -C sdk

# Optional convenience target for unrelated projects that expect a globally
# installed libaudiobridge in $(DEVKITPRO)/portlibs/wiiu.
# The projects in this workspace do NOT need this target.
sdk-install: sdk
	$(MAKE) -C sdk install

examples: sdk
	$(MAKE) -C examples/pcm_test_plugin
	$(MAKE) -C examples/mic_test_plugin

package: all
	mkdir -p $(DIST)/modules $(DIST)/plugins
	cp module/homebrew_audiobridge.wms $(DIST)/modules/
	cp examples/pcm_test_plugin/pcm_test.wps examples/mic_test_plugin/mic_test.wps $(DIST)/plugins/
	@echo "Copy $(ROOT)/dist/sd/* onto the SD card. The example plugins are for testing."

host-tests:
	bash tests/host/run_tests.sh

check-env:
	bash tools/verify-toolchain.sh

clean:
	rm -rf module/build sdk/build examples/pcm_test_plugin/build examples/mic_test_plugin/build tests/host/build dist
	rm -f module/homebrew_audiobridge.wms module/homebrew_audiobridge.elf sdk/libaudiobridge.a \
	      examples/pcm_test_plugin/pcm_test.wps examples/pcm_test_plugin/pcm_test.elf \
	      examples/mic_test_plugin/mic_test.wps examples/mic_test_plugin/mic_test.elf
