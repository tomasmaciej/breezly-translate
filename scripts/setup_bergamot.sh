#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SDK_DIR="${ROOT_DIR}/third_party/bergamot-translator"
MODELS_DIR="${ROOT_DIR}/models"
BERGAMOT_REPO="https://github.com/browsermt/bergamot-translator.git"
REGISTRY_URL="${BREEZLY_MODELS_REGISTRY_URL:-https://storage.googleapis.com/moz-fx-translations-data--303e-prod-translations-data/db/models.json}"

DO_SDK=0
DO_MODELS=0
PREFERRED_ARCH=""
PAIRS=()

usage() {
    cat <<EOF
Usage: $(basename "$0") [OPTIONS]

Prepares Mozilla Bergamot SDK and/or official Firefox Translations models for Breezly.

Options:
  --all                   Clone/update Bergamot SDK and download default models (en-pl, pl-en)
  --sdk                   Clone/update browsermt/bergamot-translator into third_party/
  --models <p1> [p2 ...]  Download language pairs (e.g. en-pl pl-en en-de) into models/
                          from Mozilla's official GCS model registry and generate models/manifest.ini
  --arch <name>           Preferred model architecture: base-memory, base, or tiny
                          (default: newest Release preferring base-memory > base > tiny)
  -h, --help              Show this help message

Examples:
  ./scripts/setup_bergamot.sh --all
  ./scripts/setup_bergamot.sh --models en-pl pl-en
  ./scripts/setup_bergamot.sh --models en-pl --arch tiny
EOF
}

if [[ $# -eq 0 ]]; then
    usage
    exit 1
fi

while [[ $# -gt 0 ]]; do
    case "$1" in
        --all)
            DO_SDK=1
            DO_MODELS=1
            if [[ ${#PAIRS[@]} -eq 0 ]]; then
                PAIRS=("en-pl" "pl-en")
            fi
            shift
            ;;
        --sdk)
            DO_SDK=1
            shift
            ;;
        --models)
            DO_MODELS=1
            shift
            while [[ $# -gt 0 && "$1" != -* ]]; do
                PAIRS+=("$1")
                shift
            done
            if [[ ${#PAIRS[@]} -eq 0 ]]; then
                PAIRS=("en-pl" "pl-en")
            fi
            ;;
        --arch)
            if [[ $# -lt 2 ]]; then
                echo "Error: --arch requires a value (base-memory, base, or tiny)." >&2
                exit 1
            fi
            PREFERRED_ARCH="$2"
            shift 2
            ;;
        --arch=*)
            PREFERRED_ARCH="${1#--arch=}"
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "Unknown option: $1" >&2
            usage
            exit 1
            ;;
    esac
done

require_cmd() {
    if ! command -v "$1" >/dev/null 2>&1; then
        echo "Error: required command '$1' not found in PATH." >&2
        exit 1
    fi
}

if [[ $DO_SDK -eq 1 ]]; then
    require_cmd git
    mkdir -p "$(dirname "${SDK_DIR}")"
    if [[ -d "${SDK_DIR}/.git" ]]; then
        echo "==> Updating existing Bergamot SDK in ${SDK_DIR}"
        git -C "${SDK_DIR}" submodule update --init --recursive
    else
        echo "==> Cloning browsermt/bergamot-translator into ${SDK_DIR}"
        git clone --depth 1 --recurse-submodules --shallow-submodules "${BERGAMOT_REPO}" "${SDK_DIR}"
    fi
    echo "==> Bergamot SDK ready at ${SDK_DIR}"
fi

if [[ $DO_MODELS -eq 1 ]]; then
    require_cmd python3

    mkdir -p "${MODELS_DIR}"
    echo "==> Fetching Mozilla official translations registry (models.json)..."

    python3 - "${REGISTRY_URL}" "${MODELS_DIR}" "${PREFERRED_ARCH}" "${PAIRS[@]}" <<'PYEOF'
import gzip
import json
import shutil
import sys
import urllib.request
from pathlib import Path

registry_url = sys.argv[1]
models_dir = Path(sys.argv[2])
preferred_arch = sys.argv[3].strip()
raw_pairs = sys.argv[4:]

# Deduplicate requested pairs while preserving CLI order.
pairs = list(dict.fromkeys(raw_pairs))

def fetch_to_file(url: str, dest: Path) -> None:
    tmp = dest.with_name(dest.name + ".part")
    try:
        req = urllib.request.Request(url, headers={"User-Agent": "breezly-translate-setup/1.0"})
        with urllib.request.urlopen(req, timeout=120) as resp, tmp.open("wb") as out:
            shutil.copyfileobj(resp, out)
        tmp.replace(dest)
    except Exception:
        tmp.unlink(missing_ok=True)
        raise

registry_path = models_dir / ".models.json"
fetch_to_file(registry_url, registry_path)

data = json.loads(registry_path.read_text(encoding="utf-8"))
base_url = str(data.get("baseUrl", "")).rstrip("/")
models_map = data.get("models", {})
if not base_url or not isinstance(models_map, dict):
    raise SystemExit("Unexpected models.json schema: missing 'baseUrl' or 'models'")

def pick_candidate(direction: str, candidates: list[dict], pref_arch: str) -> dict:
    if not candidates:
        raise SystemExit(f"No model candidates listed for '{direction}'")

    arch_order = ["base-memory", "base", "tiny"]
    if pref_arch:
        arch_order = [pref_arch] + [a for a in arch_order if a != pref_arch]

    def score(item: dict) -> tuple[int, int, str, str]:
        status = str(item.get("releaseStatus", ""))
        if status == "Release":
            status_score = 2
        elif status == "Nightly":
            status_score = 1
        else:
            status_score = 0

        arch = str(item.get("architecture", ""))
        try:
            arch_score = len(arch_order) - arch_order.index(arch)
        except ValueError:
            arch_score = 0

        date_str = str(item.get("date", ""))
        ver_str = str(item.get("version", ""))
        if pref_arch:
            return (1 if arch == pref_arch else 0, status_score, date_str, ver_str)
        return (status_score, arch_score, date_str, ver_str)

    # Higher score wins: Release > Nightly, preferred architecture, newest date/version.
    return max(candidates, key=score)

def download_artifact(file_meta: dict, dest_dir: Path) -> Path:
    rel_path = str(file_meta["path"]).lstrip("/")
    url = f"{base_url}/{rel_path}"
    filename = Path(rel_path).name
    out_name = filename[:-3] if filename.endswith(".gz") else filename
    dest_dir.mkdir(parents=True, exist_ok=True)
    out_path = dest_dir / out_name

    if out_path.exists() and out_path.stat().st_size > 1024:
        print(f"    [cached] {out_path.relative_to(models_dir)}")
        return out_path

    dl_path = dest_dir / (filename + ".dl")
    out_tmp = dest_dir / (out_name + ".tmp")
    try:
        fetch_to_file(url, dl_path)
        if filename.endswith(".gz"):
            with dl_path.open("rb") as fh:
                magic = fh.read(2)
            if magic != b"\x1f\x8b":
                raise RuntimeError(f"Downloaded file from {url} is not valid gzip")
            with gzip.open(dl_path, "rb") as gz_in, out_tmp.open("wb") as raw_out:
                shutil.copyfileobj(gz_in, raw_out)
            out_tmp.replace(out_path)
        else:
            dl_path.replace(out_path)
    except Exception as exc:
        raise RuntimeError(f"Failed to download {url}: {exc}") from exc
    finally:
        dl_path.unlink(missing_ok=True)
        out_tmp.unlink(missing_ok=True)

    print(f"    [ok]     {out_path.relative_to(models_dir)} ({out_path.stat().st_size // 1024} KiB)")
    return out_path

manifest_sections = [
    "# Auto-generated by scripts/setup_bergamot.sh from Mozilla official GCS translations registry\n"
]

for raw_pair in pairs:
    if "-" not in raw_pair:
        raise SystemExit(f"Invalid pair '{raw_pair}': expected hyphenated format like 'en-pl'")
    src, dst = raw_pair.split("-", 1)
    if raw_pair not in models_map:
        available = ", ".join(sorted(k for k in models_map.keys() if src in k)[:10])
        raise SystemExit(
            f"Pair '{raw_pair}' not found in Mozilla models.json (related: {available})"
        )

    cand = pick_candidate(raw_pair, models_map[raw_pair], preferred_arch)
    files = cand.get("files", {})
    arch = cand.get("architecture", "unknown")
    status = cand.get("releaseStatus", "unknown")
    version = str(cand.get("version") or "1.0").strip() or "1.0"
    pair_dir = models_dir / raw_pair

    print(f"==> Downloading Mozilla Bergamot model for {src}->{dst} (arch={arch}, status={status})...")

    if "model" not in files or not files["model"]:
        raise SystemExit(f"Registry entry for '{raw_pair}' is missing 'files.model'")
    model_file = download_artifact(files["model"], pair_dir)

    vocab_files = []
    if "vocab" in files and files["vocab"]:
        vocab_files.append(download_artifact(files["vocab"], pair_dir))
    else:
        if "srcVocab" in files and files["srcVocab"]:
            vocab_files.append(download_artifact(files["srcVocab"], pair_dir))
        if "trgVocab" in files and files["trgVocab"]:
            vocab_files.append(download_artifact(files["trgVocab"], pair_dir))
    if not vocab_files:
        raise SystemExit(f"Registry entry for '{raw_pair}' has no vocab/srcVocab/trgVocab entries")

    shortlist_file = None
    if "lexicalShortlist" in files and files["lexicalShortlist"]:
        shortlist_file = download_artifact(files["lexicalShortlist"], pair_dir)

    total_disk = model_file.stat().st_size + sum(v.stat().st_size for v in vocab_files)
    if shortlist_file:
        total_disk += shortlist_file.stat().st_size
    resident_est = max(32 * 1024 * 1024, total_disk * 2)
    peak_est = resident_est * 2
    workspace_est = 64 * 1024 * 1024

    vocabs_rel = ", ".join(str(v.relative_to(models_dir)) for v in vocab_files)
    sec = [
        f"[model.{raw_pair}]",
        "engine = bergamot",
        f"version = {version}",
        f"pairs = {src}->{dst}",
        f"model = {model_file.relative_to(models_dir)}",
        f"vocab = {vocabs_rel}",
    ]
    if shortlist_file:
        sec.append(f"shortlist = {shortlist_file.relative_to(models_dir)}")
    sec.extend([
        f"resident_memory_bytes = {resident_est}",
        f"loading_peak_bytes = {peak_est}",
        f"workspace_memory_bytes = {workspace_est}",
        "max_concurrency = 1",
        "max_input_bytes = 16384",
        "",
    ])
    manifest_sections.append("\n".join(sec))

manifest_path = models_dir / "manifest.ini"
manifest_tmp = models_dir / "manifest.ini.tmp"
manifest_tmp.write_text("\n".join(manifest_sections), encoding="utf-8", newline="\n")
manifest_tmp.replace(manifest_path)
print(f"==> Wrote {manifest_path}")
PYEOF
fi

cat <<EOF

Next steps:
  cmake --preset bergamot-native
  cmake --build --preset bergamot-native
  ctest --preset bergamot-native --output-on-failure
  ./build/bergamot-native/breezly_bergamot_cli \\
      --manifest=models/manifest.ini --from=en --to=pl --placeholders --stats \\
      --text="Hello {player_name}, restore 50 HP at https://example.com!"
EOF
