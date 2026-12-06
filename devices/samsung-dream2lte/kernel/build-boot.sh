#!/bin/bash
set -euo pipefail
exec "$(cd "$(dirname "${BASH_SOURCE[0]}")/../../samsung-dream/kernel" && pwd)/build-boot.sh" --device dream2lte "$@"
