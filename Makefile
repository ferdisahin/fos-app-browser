# Builds inside a container of Debian sid for arm64, see Dockerfile. The headers of FOS TV: https://github.com/ferdisahin/fos-tv
SDK ?= ../fos-tv/sdk
CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -Werror
OUT ?= build
ENGINE = wpe-webkit-2.0 wpe-platform-headless-2.0 libsoup-3.0 gio-unix-2.0

all: $(OUT)/fos-screen $(OUT)/libgstfos.so

$(OUT)/page.inc: page.js
	mkdir -p $(OUT)
	(printf 'static const char page_script[] = {'; od -An -v -tu1 page.js | sed 's/  */,/g;s/^,//;s/$$/,/'; printf '0};\n') > $@

$(OUT)/fos-screen: main.c $(OUT)/page.inc $(SDK)/fos_screen.h
	$(CC) $(CFLAGS) -std=gnu11 -I$(SDK) -I$(OUT) -o $@ main.c $$(pkg-config --cflags --libs $(ENGINE))

$(OUT)/libgstfos.so: audio.c
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) -std=gnu11 -shared -fPIC -o $@ audio.c $$(pkg-config --cflags --libs gstreamer-audio-1.0)

# The engine and all it needs, as one file that is read without unpacking it.
$(OUT)/system.img: all bundle.py
	rm -rf /tmp/system
	python3 -I bundle.py /tmp/system $(OUT)/fos-screen $(OUT)/libgstfos.so
	mksquashfs /tmp/system $@ -comp zstd -Xcompression-level 19 -b 256K -all-root -noappend -quiet -no-progress

# The same for kernels without zstd, such as those of test machines. Quick to make, and larger.
$(OUT)/test.img: all bundle.py
	rm -rf /tmp/system
	python3 -I bundle.py /tmp/system $(OUT)/fos-screen $(OUT)/libgstfos.so
	mksquashfs /tmp/system $@ -comp gzip -Xcompression-level 1 -b 256K -all-root -noappend -quiet -no-progress

clean:
	rm -rf $(OUT)

.PHONY: all clean
