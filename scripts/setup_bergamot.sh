#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SDK_DIR="${ROOT_DIR}/third_party/bergamot-translator"
MODELS_DIR="${ROOT_DIR}/models"
BERGAMOT_REPO="https://github.com/browsermt/bergamot-translator.git"
# Default pinned commit SHA for reproducible native Bergamot SDK builds.
DEFAULT_BERGAMOT_COMMIT="9271618ebbdc5d21ac4dc4df9e72beb7ce644774"
BERGAMOT_COMMIT="${BREEZLY_BERGAMOT_COMMIT:-${DEFAULT_BERGAMOT_COMMIT}}"
REGISTRY_URL="${BREEZLY_MODELS_REGISTRY_URL:-https://storage.googleapis.com/moz-fx-translations-data--303e-prod-translations-data/db/models.json}"

DO_SDK=0
DO_MODELS=0
ALLOW_UNVERIFIED_SHA=0
PREFERRED_ARCH=""
PAIRS=()

usage() {
    cat <<EOF
Usage: $(basename "$0") [OPTIONS]

Prepares Mozilla Bergamot SDK and/or official Firefox Translations models for Breezly.

Options:
  --all                   Clone/update Bergamot SDK and download default models (en-pl, pl-en)
  --sdk                   Clone/update browsermt/bergamot-translator into third_party/
                          (defaults to pinned commit ${DEFAULT_BERGAMOT_COMMIT})
  --commit <sha|latest>   Override Bergamot SDK checkout with a 40-char Git commit SHA or 'latest'
                          (or set BREEZLY_BERGAMOT_COMMIT)
  --models <p1> [p2 ...]  Download language pairs (e.g. en-pl pl-en en-de) into models/
                          from Mozilla's official GCS model registry and update models/manifest.ini
  --arch <name>           Preferred model architecture: base-memory, base, or tiny
                          (default: newest Release preferring base-memory > base > tiny)
  --allow-unverified-sha  Allow downloading artifacts whose registry entry lacks a 64-hex SHA-256
                          (not recommended; default requires valid SHA-256 verification)
  -h, --help              Show this help message

Examples:
  ./scripts/setup_bergamot.sh --all
  ./scripts/setup_bergamot.sh --sdk --commit <40-char-sha>
  ./scripts/setup_bergamot.sh --sdk --commit latest
  ./scripts/setup_bergamot.sh --models en-pl pl-en
  ./scripts/setup_bergamot.sh --models en-de --arch tiny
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
        --commit)
            if [[ $# -lt 2 ]]; then
                echo "Error: --commit requires a 40-character Git commit SHA or 'latest'." >&2
                exit 1
            fi
            BERGAMOT_COMMIT="$2"
            shift 2
            ;;
        --commit=*)
            BERGAMOT_COMMIT="${1#--commit=}"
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
        --allow-unverified-sha)
            ALLOW_UNVERIFIED_SHA=1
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
    if [[ "${BERGAMOT_COMMIT}" != "latest" ]]; then
        if [[ ! "${BERGAMOT_COMMIT}" =~ ^[0-9a-fA-F]{40}$ ]]; then
            echo "Error: BERGAMOT_COMMIT ('${BERGAMOT_COMMIT}') must be a full 40-character hex Git SHA or 'latest'." >&2
            exit 1
        fi
        BERGAMOT_COMMIT="${BERGAMOT_COMMIT,,}"
    fi
    mkdir -p "$(dirname "${SDK_DIR}")"
    if [[ -d "${SDK_DIR}/.git" ]]; then
        echo "==> Updating existing Bergamot SDK in ${SDK_DIR}"
        if [[ "${BERGAMOT_COMMIT}" == "latest" ]]; then
            git -C "${SDK_DIR}" fetch --depth 1 origin HEAD
            git -C "${SDK_DIR}" checkout --detach FETCH_HEAD
        else
            git -C "${SDK_DIR}" fetch --depth 1 origin "${BERGAMOT_COMMIT}"
            git -C "${SDK_DIR}" checkout --detach "${BERGAMOT_COMMIT}"
        fi
        git -C "${SDK_DIR}" submodule update --init --recursive --depth 1
    else
        echo "==> Cloning browsermt/bergamot-translator into ${SDK_DIR}"
        if [[ "${BERGAMOT_COMMIT}" != "latest" ]]; then
            git init "${SDK_DIR}"
            git -C "${SDK_DIR}" remote add origin "${BERGAMOT_REPO}"
            git -C "${SDK_DIR}" fetch --depth 1 origin "${BERGAMOT_COMMIT}"
            git -C "${SDK_DIR}" checkout --detach FETCH_HEAD
            git -C "${SDK_DIR}" submodule update --init --recursive --depth 1
        else
            git clone --depth 1 --recurse-submodules --shallow-submodules "${BERGAMOT_REPO}" "${SDK_DIR}"
        fi
    fi
    echo "==> Bergamot SDK ready at ${SDK_DIR} ($(git -C "${SDK_DIR}" rev-parse --short HEAD))"
fi

if [[ $DO_MODELS -eq 1 ]]; then
    require_cmd python3

    mkdir -p "${MODELS_DIR}"
    echo "==> Fetching Mozilla official translations registry (models.json)..."

    python3 - "${REGISTRY_URL}" "${MODELS_DIR}" "${PREFERRED_ARCH}" "${ALLOW_UNVERIFIED_SHA}" "${PAIRS[@]}" <<'PYEOF'
import gzip
import hashlib
import json
import re
import sys
import urllib.parse
import urllib.request
from pathlib import Path

MAX_REGISTRY_BYTES = 16 * 1024 * 1024
MAX_DOWNLOAD_BYTES = 512 * 1024 * 1024
MAX_DECOMPRESSED_BYTES = 512 * 1024 * 1024
COPY_CHUNK_BYTES = 256 * 1024

SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
SAFE_PAIR_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_-]{1,31}$")
SAFE_LANG_RE = re.compile(r"^[A-Za-z]{2,3}(?:-[A-Za-z0-9]{2,4}){0,2}$")
SAFE_VERSION_RE = re.compile(r"^[A-Za-z0-9._+-]{1,64}$")
SAFE_FILENAME_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$")

registry_url = sys.argv[1]
models_dir = Path(sys.argv[2]).resolve()
preferred_arch = sys.argv[3].strip()
allow_unverified_sha = sys.argv[4] == "1"
raw_pairs = sys.argv[5:]

pairs = list(dict.fromkeys(raw_pairs))

def validate_https_url(url: str) -> None:
    parsed = urllib.parse.urlparse(url)
    if parsed.scheme != "https" or not parsed.netloc:
        raise RuntimeError(f"Refusing non-HTTPS URL: {url}")

class HttpsOnlyRedirectHandler(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        target = urllib.parse.urljoin(req.full_url, newurl)
        validate_https_url(target)
        return super().redirect_request(req, fp, code, msg, headers, target)

def build_https_opener() -> urllib.request.OpenerDirector:
    # Restrict opener to HTTPS only so http://, file://, and ftp:// cannot be reached even via
    # server redirects.
    opener = urllib.request.OpenerDirector()
    opener.add_handler(urllib.request.HTTPSHandler())
    opener.add_handler(HttpsOnlyRedirectHandler())
    opener.add_handler(urllib.request.HTTPErrorProcessor())
    opener.add_handler(urllib.request.HTTPDefaultErrorHandler())
    return opener

HTTPS_OPENER = build_https_opener()

def copy_bounded(src_stream, dst_stream, max_bytes: int, label: str) -> int:
    total = 0
    while True:
        chunk = src_stream.read(COPY_CHUNK_BYTES)
        if not chunk:
            break
        total += len(chunk)
        if total > max_bytes:
            raise RuntimeError(f"{label} exceeded safety limit ({max_bytes} bytes)")
        dst_stream.write(chunk)
    return total

def fetch_to_file(url: str, dest: Path, max_bytes: int) -> None:
    validate_https_url(url)
    tmp = dest.with_name(dest.name + ".part")
    try:
        req = urllib.request.Request(url, headers={"User-Agent": "breezly-translate-setup/1.0"})
        with HTTPS_OPENER.open(req, timeout=120) as resp, tmp.open("wb") as out:
            final_url = resp.geturl()
            if final_url:
                validate_https_url(final_url)
            copy_bounded(resp, out, max_bytes, f"Download from {url}")
        tmp.replace(dest)
    except Exception:
        tmp.unlink(missing_ok=True)
        raise

def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        while True:
            chunk = fh.read(COPY_CHUNK_BYTES)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()

def extract_expected_sha(file_meta: dict, label: str) -> str:
    raw = str(file_meta.get("sha256", "")).strip().lower()
    if not raw:
        if allow_unverified_sha:
            return ""
        raise RuntimeError(
            f"Missing SHA-256 digest for {label} (pass --allow-unverified-sha to bypass)"
        )
    if not SHA256_RE.match(raw):
        raise RuntimeError(f"Malformed SHA-256 digest for {label}: {raw!r}")
    return raw

def version_key(ver_str: str) -> tuple:
    main_part, sep, pre_part = ver_str.partition("-")
    main_tokens = tuple(
        (1, int(tok), "") if tok.isdigit() else (0, 0, tok)
        for tok in re.split(r"[._+]", main_part)
        if tok
    )
    # Stable releases (no '-' pre-release suffix) sort higher than pre-releases.
    is_release = 0 if sep else 1
    pre_tokens = (
        tuple(
            (1, int(tok), "") if tok.isdigit() else (0, 0, tok)
            for tok in re.split(r"[.\-_+]", pre_part)
            if tok
        )
        if sep
        else ()
    )
    return (main_tokens, is_release, pre_tokens)

registry_path = models_dir / ".models.json"
fetch_to_file(registry_url, registry_path, MAX_REGISTRY_BYTES)

data = json.loads(registry_path.read_text(encoding="utf-8"))
base_url = str(data.get("baseUrl", "")).rstrip("/")
models_map = data.get("models", {})
if not base_url or not isinstance(models_map, dict):
    raise SystemExit("Unexpected models.json schema: missing 'baseUrl' or 'models'")
validate_https_url(base_url)

def pick_candidate(direction: str, candidates: list[dict], pref_arch: str) -> dict:
    if not candidates:
        raise SystemExit(f"No model candidates listed for '{direction}'")

    arch_order = ["base-memory", "base", "tiny"]
    if pref_arch:
        arch_order = [pref_arch] + [a for a in arch_order if a != pref_arch]

    def score(item: dict) -> tuple:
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
        ver_tuple = version_key(str(item.get("version", "")))
        if pref_arch:
            return (1 if arch == pref_arch else 0, status_score, date_str, ver_tuple)
        return (status_score, arch_score, date_str, ver_tuple)

    return max(candidates, key=score)

def verify_metadata(
    path: Path, file_meta: dict, expected_sha: str, *, check_size: bool, check_sha: bool
) -> None:
    if check_size:
        expected_size = file_meta.get("size")
        if isinstance(expected_size, int) and not isinstance(expected_size, bool) and expected_size > 0:
            actual_size = path.stat().st_size
            if actual_size != expected_size:
                raise RuntimeError(
                    f"Downloaded size mismatch for {path.name}: expected {expected_size}, got {actual_size}"
                )
    if check_sha and expected_sha:
        actual_sha = sha256_file(path)
        if actual_sha != expected_sha:
            raise RuntimeError(
                f"SHA-256 mismatch for {path.name}: expected {expected_sha}, got {actual_sha}"
            )

def download_artifact(file_meta: dict, dest_dir: Path) -> Path:
    rel_path = str(file_meta["path"]).lstrip("/")
    if not rel_path or ".." in Path(rel_path).parts or "\\" in rel_path:
        raise RuntimeError(f"Unsafe artifact path in registry: {rel_path!r}")
    url = f"{base_url}/{rel_path}"
    filename = Path(rel_path).name
    out_name = filename[:-3] if filename.endswith(".gz") else filename
    if not SAFE_FILENAME_RE.match(out_name) or out_name in (".", ".."):
        raise RuntimeError(f"Unsafe artifact filename in registry: {filename!r}")

    expected_sha = extract_expected_sha(file_meta, filename)
    dest_dir.mkdir(parents=True, exist_ok=True)
    out_path = (dest_dir / out_name).resolve()
    if not out_path.is_relative_to(models_dir):
        raise RuntimeError(f"Resolved artifact path escapes models directory: {out_path}")

    expected_size = file_meta.get("size")
    if out_path.is_file():
        if expected_sha and sha256_file(out_path) == expected_sha:
            print(f"    [cached] {out_path.relative_to(models_dir).as_posix()}")
            return out_path
        if (
            not expected_sha
            and allow_unverified_sha
            and not filename.endswith(".gz")
            and isinstance(expected_size, int) and not isinstance(expected_size, bool)
            and expected_size > 0
            and out_path.stat().st_size == expected_size
        ):
            print(f"    [cached] {out_path.relative_to(models_dir).as_posix()}")
            return out_path

    dl_path = dest_dir / (filename + ".dl")
    out_tmp = dest_dir / (out_name + ".tmp")
    try:
        fetch_to_file(url, dl_path, MAX_DOWNLOAD_BYTES)
        verify_metadata(
            dl_path,
            file_meta,
            expected_sha,
            check_size=True,
            check_sha=not filename.endswith(".gz"),
        )
        if filename.endswith(".gz"):
            with dl_path.open("rb") as fh:
                magic = fh.read(2)
            if magic != b"\x1f\x8b":
                raise RuntimeError(f"Downloaded file from {url} is not valid gzip")
            with gzip.open(dl_path, "rb") as gz_in, out_tmp.open("wb") as raw_out:
                decompressed = copy_bounded(
                    gz_in, raw_out, MAX_DECOMPRESSED_BYTES, f"Decompression of {filename}"
                )
            if decompressed == 0:
                raise RuntimeError(f"Decompressed file {out_name} is empty")
            verify_metadata(
                out_tmp, file_meta, expected_sha, check_size=False, check_sha=True
            )
            out_tmp.replace(out_path)
        else:
            if dl_path.stat().st_size == 0:
                raise RuntimeError(f"Downloaded file {out_name} is empty")
            dl_path.replace(out_path)
    except Exception as exc:
        raise RuntimeError(f"Failed to download {url}: {exc}") from exc
    finally:
        dl_path.unlink(missing_ok=True)
        out_tmp.unlink(missing_ok=True)

    print(
        f"    [ok]     {out_path.relative_to(models_dir).as_posix()} "
        f"({out_path.stat().st_size // 1024} KiB)"
    )
    return out_path

def parse_existing_manifest(path: Path) -> dict[str, str]:
    sections: dict[str, str] = {}
    if not path.exists():
        return sections
    current_id = None
    current_lines: list[str] = []
    for raw_line in path.read_text(encoding="utf-8-sig").splitlines():
        stripped = raw_line.strip()
        if stripped.startswith("[model.") and stripped.endswith("]"):
            if current_id is not None:
                sections[current_id] = "\n".join(current_lines).rstrip() + "\n"
            current_id = stripped[len("[model.") : -1].strip()
            current_lines = [raw_line]
        elif current_id is not None:
            current_lines.append(raw_line)
    if current_id is not None:
        sections[current_id] = "\n".join(current_lines).rstrip() + "\n"
    return sections

def split_direction_pair(raw_pair: str, cand: dict) -> tuple[str, str]:
    src = str(cand.get("sourceLanguage", "")).strip()
    dst = str(cand.get("targetLanguage", "")).strip()
    if src and dst:
        return src, dst
    if "-" not in raw_pair:
        raise SystemExit(f"Invalid pair '{raw_pair}': expected hyphenated format like 'en-pl'")
    parts = raw_pair.split("-", 1)
    return parts[0], parts[1]

manifest_path = models_dir / "manifest.ini"
merged_sections = parse_existing_manifest(manifest_path)

for raw_pair in pairs:
    if not SAFE_PAIR_RE.match(raw_pair):
        raise SystemExit(f"Invalid pair identifier '{raw_pair}'")
    if raw_pair not in models_map:
        prefix = raw_pair.split("-", 1)[0]
        available = ", ".join(sorted(k for k in models_map.keys() if prefix in k)[:10])
        raise SystemExit(
            f"Pair '{raw_pair}' not found in Mozilla models.json (related: {available})"
        )

    cand = pick_candidate(raw_pair, models_map[raw_pair], preferred_arch)
    src, dst = split_direction_pair(raw_pair, cand)
    if not SAFE_LANG_RE.match(src) or not SAFE_LANG_RE.match(dst):
        raise SystemExit(f"Unsafe language tags in registry for '{raw_pair}': {src!r}->{dst!r}")
    files = cand.get("files", {})
    arch = cand.get("architecture", "unknown")
    status = cand.get("releaseStatus", "unknown")
    version = str(cand.get("version") or "1.0").strip() or "1.0"
    if not SAFE_VERSION_RE.match(version):
        raise SystemExit(f"Unsafe version string in registry for '{raw_pair}': {version!r}")
    pair_dir = (models_dir / raw_pair).resolve()
    if not pair_dir.is_relative_to(models_dir):
        raise SystemExit(f"Unsafe pair directory for '{raw_pair}'")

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

    vocabs_rel = ", ".join(v.relative_to(models_dir).as_posix() for v in vocab_files)
    sec = [
        f"[model.{raw_pair}]",
        "engine = bergamot",
        f"version = {version}",
        f"pairs = {src}->{dst}",
        f"model = {model_file.relative_to(models_dir).as_posix()}",
        f"vocab = {vocabs_rel}",
    ]
    if shortlist_file:
        sec.append(f"shortlist = {shortlist_file.relative_to(models_dir).as_posix()}")
    sec.extend([
        f"resident_memory_bytes = {resident_est}",
        f"loading_peak_bytes = {peak_est}",
        f"workspace_memory_bytes = {workspace_est}",
        "max_concurrency = 1",
        "max_input_bytes = 16384",
        "",
    ])
    merged_sections[raw_pair] = "\n".join(sec)

header = (
    "# Auto-generated by scripts/setup_bergamot.sh from Mozilla official GCS translations registry\n"
)
manifest_tmp = models_dir / "manifest.ini.tmp"
manifest_tmp.write_text(
    header + "\n" + "\n".join(merged_sections.values()),
    encoding="utf-8",
    newline="\n",
)
manifest_tmp.replace(manifest_path)
print(f"==> Wrote {manifest_path} ({len(merged_sections)} model section(s))")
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
