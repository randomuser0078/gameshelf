/* Game Shelf's version (b16): the one number for players and bug reports, the same in Game Shelf (gameshelf.pro VERSION;
   tools/release/make_release.py refuses a release where the two differ). Semantic versioning: 0.y.z until a first full
   release; CHANGELOG.md says what each version changed. SWR_RUNTIME_VERSION (main.c) is the SwitchRecomp base we started from */
#pragma once
#define GS_VERSION "0.1.15"
/* the version as a findable tag in the binary: tools/runtime_check.py records which version each check was of */
__attribute__((used)) static const char gs_version_tag[] = "GameShelfVersion=" GS_VERSION;
