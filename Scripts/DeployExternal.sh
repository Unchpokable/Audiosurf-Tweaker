#!/usr/bin/env bash
# Builds the same distributable bundle as Deploy.sh, but into a folder next to the repository:
# ../<repository-name>-Builds/distr instead of <repository>/distr.
#
# Same bundle, same steps, one different output folder: this script only exports TWEAKER_DIST_DIR,
# which Deploy.sh honors, and hands its arguments over - so the two cannot drift apart.
#
# Why the bundle is built outside the repository at all. DeepSeek Harness stamps its workspace root
# with a Low mandatory integrity label - S-1-16-4096, "IL 0x1000" - and that label's ACE is
# inheritable: every object created anywhere under the repository picks it up, including a bundle
# built into <repository>/distr, and including one built from a medium-integrity shell. A
# Low-labelled TweakerUI.exe cannot write to the user's medium-integrity files, so such a bundle
# does not work. A folder next to the repository inherits nothing from that root, which is the whole
# point of this script.
#
# What this does and does not move:
#   - Only the bundle moves. Intermediates (bin/, obj/, the CMake build trees) stay in the
#     repository; they are never shipped, and a medium-integrity process may write into Low-labelled
#     folders regardless.
#   - The builds folder is outside the workspace, so a confined (workspace-write) session cannot
#     write there; run this in a session with full file access.
#   - The update manifest is written for the external folder, so the bundle is complete.
#   - <repository>/distr is left alone: this does not clean or replace it.
#
# Usage: Scripts/DeployExternal.sh [Configuration] [Runtime] [UpdateChannel] [UpdateBuild]

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(dirname "$SCRIPT_DIR")"
REPO_NAME="$(basename "$REPO_ROOT")"
PARENT_DIR="$(dirname "$REPO_ROOT")"
BUILDS_ROOT="$PARENT_DIR/$REPO_NAME-Builds"

# The one assumption behind the label story is that this folder is outside the workspace root.
case "$BUILDS_ROOT" in
    "$REPO_ROOT"/*)
        echo "ERROR: refusing to build into $BUILDS_ROOT - it is inside the repository" >&2
        exit 1
        ;;
esac

export TWEAKER_DIST_DIR="$BUILDS_ROOT/distr"
echo "==> External bundle into $TWEAKER_DIST_DIR"
echo "    (outside the repository, so it inherits no workspace integrity label)"

exec bash "$SCRIPT_DIR/Deploy.sh" "$@"
