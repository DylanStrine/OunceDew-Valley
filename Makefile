# SPDX-License-Identifier: MIT
BUILD_IMAGE ?= ounce-devkit:latest
DOTNET      ?= $(CURDIR)/work/sts2/work/dotnet-sdk/dotnet
# Parallel compile jobs inside Docker (build.py sets this from Docker Desktop's CPUs and memory).
JOBS        ?= 8

.PHONY: smapi smapi-source smapi-build package-smapi all setup coreclr host managed package clean monogame host-monogame managed-monogame package-monogame stardew host-stardew managed-stardew package-stardew

all: host managed package

setup:
	sh tools/setup.sh

# The Switch 2 CoreCLR, built by the STS2 port's own script into work/sts2/build/coreclr-switch2.
# The runtime's build.sh normally generates artifacts/obj/_version.c (every add_*_clr target
# lists it); the STS2 script calls CMake directly, so generate it first.
RUNTIME_SRC := work/sts2/work/dotnet-runtime
# Fixes to the STS2 CoreCLR fork are kept in patches/ (see patches/README.md) and applied
# here once each, in name order. Applied patches are listed in $(PATCH_STAMP), since a patch
# that a later one builds on no longer reverse-applies on its own. A patch not listed is
# applied, or recorded as already applied if it reverse-applies cleanly.
PATCH_STAMP := $(RUNTIME_SRC)/.ounce-applied-patches
coreclr:
	@touch $(PATCH_STAMP); \
	for p in $(CURDIR)/patches/*.patch; do \
	    n=$$(basename $$p); \
	    if grep -qxF "$$n" $(PATCH_STAMP); then \
	        echo "already applied: $$n"; \
	    elif git -C $(RUNTIME_SRC) apply --check "$$p" 2>/dev/null; then \
	        git -C $(RUNTIME_SRC) apply "$$p" && echo "$$n" >> $(PATCH_STAMP) && echo "applied: $$n" || exit 1; \
	    elif git -C $(RUNTIME_SRC) apply --reverse --check "$$p" 2>/dev/null; then \
	        echo "$$n" >> $(PATCH_STAMP); echo "already applied: $$n"; \
	    else \
	        echo "patch does not apply: $$n" >&2; exit 1; \
	    fi; \
	done
	mkdir -p $(RUNTIME_SRC)/artifacts/obj
	bash $(RUNTIME_SRC)/eng/native/version/copy_version_files.sh
	# As ounce-the-spire-2's "make coreclr", but passing JOBS through.
	docker run --rm -e JOBS=$(JOBS) -v "$(CURDIR)/work/sts2:/work" -w /work $(BUILD_IMAGE) sh /work/runtime/build-coreclr-switch2.sh

host:
	# Mount work/sts2 at /work as the STS2 build does: libounce's dependency files record those paths.
	docker run --rm -e JOBS=$(JOBS) -v "$(CURDIR)/work/sts2:/work" -v "$(CURDIR):/proj" -w /proj $(BUILD_IMAGE) sh /proj/tools/build-host.sh

managed:
	$(DOTNET) build managed/HelloSwitch2/HelloSwitch2.csproj --configuration Release --nologo

package:
	sh tools/package.sh

# Stage 2: the MonoGame test app, dotnet-monogame (dist/switch/dotnet-monogame).
monogame: host-monogame managed-monogame package-monogame

host-monogame:
	docker run --rm -e JOBS=$(JOBS) -e APP=monogame -v "$(CURDIR)/work/sts2:/work" -v "$(CURDIR):/proj" -w /proj $(BUILD_IMAGE) sh /proj/tools/build-host.sh

managed-monogame:
	$(DOTNET) build managed/HelloMonoGame/HelloMonoGame.csproj --configuration Release --nologo

package-monogame:
	sh tools/package-monogame.sh

# Stage 3: Stardew Valley (dist/switch/stardew). package-stardew copies the game's files from
# your own install on this Mac (GAME=".../Contents/MacOS" to use another); never share them.
stardew: host-stardew managed-stardew package-stardew

host-stardew:
	sh tools/game_icon.sh $(if $(GAME),"$(GAME)")
	docker run --rm -e JOBS=$(JOBS) -e APP=stardew -v "$(CURDIR)/work/sts2:/work" -v "$(CURDIR):/proj" -w /proj $(BUILD_IMAGE) sh /proj/tools/build-host.sh

managed-stardew:
	$(DOTNET) build managed/StardewLauncher/StardewLauncher.csproj --configuration Release --nologo

package-stardew:
	sh tools/package-stardew.sh $(if $(GAME),"$(GAME)")

# Stage 4: SMAPI, built from its source (work/smapi, tag $(SMAPI_TAG)), with SmapiSwitch (Harmony
# on the Switch 2) and the launcher's SMAPI mode. Needs the game files in dist (package-stardew).
SMAPI_TAG ?= 4.3.2
SMAPI_FLAGS := -c Release --nologo -p:GamePath="$(CURDIR)/dist/switch/stardew" -p:CopyToGameFolder=false
smapi: smapi-build managed-stardew package-smapi

smapi-source:
	test -d work/smapi || git clone --depth 1 --branch $(SMAPI_TAG) https://github.com/Pathoschild/SMAPI.git work/smapi
	# Switch 2 changes to SMAPI (patches/smapi; not the runtime patches in patches/*.patch).
	cd work/smapi && for p in $(CURDIR)/patches/smapi/*.patch; do \
		git apply --check "$$p" 2>/dev/null && git apply "$$p" || echo "$$p: already applied or does not apply"; \
	done

smapi-build: smapi-source
	$(DOTNET) build work/smapi/src/SMAPI/SMAPI.csproj $(SMAPI_FLAGS)
	$(DOTNET) build work/smapi/src/SMAPI.Mods.ConsoleCommands/SMAPI.Mods.ConsoleCommands.csproj $(SMAPI_FLAGS)
	$(DOTNET) build work/smapi/src/SMAPI.Mods.SaveBackup/SMAPI.Mods.SaveBackup.csproj $(SMAPI_FLAGS)
	$(DOTNET) build managed/SmapiSwitch/SmapiSwitch.csproj --configuration Release --nologo
	$(DOTNET) build managed/SwitchTweaks/SwitchTweaks.csproj --configuration Release --nologo

package-smapi:
	sh tools/package-smapi.sh

clean:
	$(MAKE) -C host clean || true
	$(MAKE) -C host clean APP=monogame || true
	$(MAKE) -C host clean APP=stardew || true
	rm -rf dist managed/HelloSwitch2/bin managed/HelloSwitch2/obj managed/HelloMonoGame/bin managed/HelloMonoGame/obj managed/StardewLauncher/bin managed/StardewLauncher/obj managed/SmapiSwitch/bin managed/SmapiSwitch/obj managed/SwitchTweaks/bin managed/SwitchTweaks/obj
