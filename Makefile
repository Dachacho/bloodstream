BLOOD ?= $(HOME)/.blood/bin/blood
# All packages pin the 0.0.22 Blood toolchain.
export BLOOD_TOOLCHAIN ?= 0.0.22
APP := Bloodstream.app/Contents
BIN := $(APP)/MacOS
BREW := /opt/homebrew
LTFLAGS := $(shell pkg-config --cflags libtorrent-rasterbar)
NATIVE := -std=c++17 -O2 -Wall -Wextra -I$(BREW)/include -Inative
MODULES := app addons posters player
VERSION := 0.2.0
DIST := build/Bloodstream-$(VERSION)-arm64.zip

.PHONY: all run check test smoke bundle dist $(MODULES)
all: $(MODULES) $(APP)/Info.plist $(APP)/Resources/Bloodstream.icns
	codesign --force --sign - Bloodstream.app

$(BIN) build player/build $(APP)/Resources:
	mkdir -p $@

$(APP)/Info.plist: Info.plist | $(BIN)
	cp $< $@

$(APP)/Resources/Bloodstream.icns: icon/Bloodstream.icns | $(APP)/Resources
	cp $< $@

# The player package links AppKit, Foundation and MediaPlayer (-framework MediaPlayer)
# for the windowed macOS surface, media keys and Now Playing.
build/engine.o: native/engine.mm native/torrent.h | build
	$(CXX) $(NATIVE) -fobjc-arc -c $< -o $@

build/torrent.o: native/torrent.cpp native/torrent.h player/build/libscheduler.a | build
	$(CXX) $(NATIVE) $(LTFLAGS) -Iplayer/build -c $< -o $@

player/build/libscheduler.a: scheduler/lib.blood scheduler/package.blood | player/build
	cd scheduler && "$(BLOOD)" build scheduler --emit staticlib --emit-header ../player/build/scheduler.h --rt-prefix bs_schedule -o ../$@

player/build/libengine.a: build/engine.o build/torrent.o | player/build
	ar rcs $@ $^

player: player/build/libengine.a player/build/libscheduler.a
$(MODULES): | $(BIN)
	cd $@ && "$(BLOOD)" build $@.main -o ../$(BIN)/$(if $(filter app,$@),Bloodstream,bloodstream-$@)

check: player/build/libengine.a player/build/libscheduler.a
	@set -e; for module in $(MODULES) scheduler icon; do (cd $$module && "$(BLOOD)" check && "$(BLOOD)" lint); done

build/offline: tests/torrent_offline_test.cpp build/torrent.o player/build/libscheduler.a
	$(CXX) $(NATIVE) -I. $(LTFLAGS) $^ $(shell pkg-config --libs libtorrent-rasterbar) -o $@

test: player/build/libengine.a build/offline
	@set -e; for module in $(MODULES) scheduler icon; do (cd $$module && "$(BLOOD)" test); done
	build/offline

build/fixture.mp4: | build
	ffmpeg -hide_banner -loglevel error -f lavfi -i 'testsrc2=duration=4:size=640x360:rate=24' -c:v mpeg4 -an -y $@

bundle: all
	./scripts/bundle_dylibs.sh

dist: bundle
	mkdir -p build
	rm -f "$(DIST)"
	ditto -c -k --keepParent Bloodstream.app "$(DIST)"
	@echo "Created $(DIST)"

smoke: bundle build/fixture.mp4 build/offline
	codesign --verify --deep --strict Bloodstream.app
	$(BIN)/bloodstream-player --headless --start 1 --subtitle "$(CURDIR)/tests/fixture.srt" -- "$(CURDIR)/build/fixture.mp4" > build/playback.log
	grep -q '^FINISHED' build/playback.log
	build/offline build/fixture.mp4 build/smoke/Library/Caches/Bloodstream/Torrents
	HOME="$(CURDIR)/build/smoke" $(BIN)/Bloodstream --smoke "$(CURDIR)/build/fixture.torrent"
	$(BIN)/Bloodstream --preview

run: all
	open Bloodstream.app
