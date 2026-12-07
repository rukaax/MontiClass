#!/usr/bin/env bash
#
# MontiClass ESP-IDF 构建入口：不依赖当前终端是否已激活 IDF 环境。
#
# 用法：
#   ./build.sh                       # 等价于 idf.py build
#   ./build.sh env                   # 打印实际使用的 IDF/cmake/ninja 路径
#   ./build.sh -p /dev/ttyUSB0 flash monitor
#   ./build.sh fullclean
#   IDF_ACTIVATE=/path/to/activate_idf_vX.Y.Z.sh ./build.sh    # 指定其它 IDF
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

IDF_ACTIVATE="${IDF_ACTIVATE:-}"
IDF_MODE=""   # cmd = idf.py 已在 PATH；python = 直接调用 tools/idf.py
IDF_PYTHON=""

die() {
    echo "错误：$*" >&2
    exit 1
}

# ---------------------------------------------------------------------------
# 1. 找到 EIM 的激活脚本（支持多版本，取版本号最大的一个）
# ---------------------------------------------------------------------------
find_activate_script() {
    if [[ -n "${IDF_ACTIVATE}" && -f "${IDF_ACTIVATE}" ]]; then
        printf '%s\n' "${IDF_ACTIVATE}"
        return 0
    fi
    local candidate
    for candidate in "${HOME}"/.espressif/tools/activate_idf_v*.sh; do
        [[ -f "${candidate}" ]] && printf '%s\n' "${candidate}"
    done | sort -V | tail -n 1
}

# ---------------------------------------------------------------------------
# 2. 解析 EIM 激活脚本导出的环境变量
#
#    激活脚本带"只能被 source、不能被执行"的保护，直接 `.` 它会 exit 1；
#    但它支持 `-e` 打印环境变量，这里按 KEY=VALUE 逐行导出，效果等价，
#    而且不会往当前 shell 里塞函数或别名。
# ---------------------------------------------------------------------------
load_eim_environment() {
    local script="$1"
    local line key value imported=0
    local path_before="${PATH}"
    local env_file
    env_file="$(mktemp "${TMPDIR:-/tmp}/idf_env.XXXXXX")"
    if ! bash "${script}" -e >"${env_file}" 2>/dev/null; then
        rm -f "${env_file}"
        return 1
    fi
    while IFS= read -r line; do
        case "${line}" in
            PATH=*|IDF_PATH=*|IDF_TOOLS_PATH=*|IDF_PYTHON_ENV_PATH=*|ESP_IDF_VERSION=*| \
            OPENOCD_SCRIPTS=*|ESP_ROM_ELF_DIR=*|ESP_CLANG_LIBS_PATH=*| \
            IDF_COMPONENT_LOCAL_STORAGE_URL=*)
                key="${line%%=*}"
                value="${line#*=}"
                if [[ "${key}" == "PATH" ]]; then
                    # -e 只打印工具链目录；真实激活是"前置"到现有 PATH，这里保持一致。
                    export PATH="${value}:${path_before}"
                else
                    export "${key}=${value}"
                fi
                imported=$((imported + 1))
                ;;
        esac
    done < "${env_file}"
    rm -f "${env_file}"

    [[ ${imported} -ge 3 && -n "${IDF_PATH:-}" ]] || return 1
    # 防御：PATH 必须仍含系统目录，避免解析异常导致所有命令不可用。
    case ":${PATH}:" in
        *:/usr/bin:*) ;;
        *) return 1 ;;
    esac
    return 0
}

# ---------------------------------------------------------------------------
# 3. 依次尝试：已有环境 -> EIM 激活脚本 -> 经典 export.sh
# ---------------------------------------------------------------------------
if command -v idf.py >/dev/null 2>&1; then
    IDF_MODE="cmd"
elif [[ -n "${IDF_PATH:-}" && -f "${IDF_PATH}/tools/idf.py" ]]; then
    IDF_MODE="python"
    IDF_PYTHON="${IDF_PYTHON_ENV_PATH:-}/bin/python3"
    [[ -x "${IDF_PYTHON}" ]] || IDF_PYTHON="$(command -v python3 || true)"
else
    activate_script="$(find_activate_script || true)"
    if [[ -n "${activate_script}" ]] && load_eim_environment "${activate_script}"; then
        IDF_MODE="python"
        IDF_PYTHON="${IDF_PYTHON_ENV_PATH}/bin/python3"
    elif [[ -n "${IDF_PATH:-}" && -f "${IDF_PATH}/export.sh" ]]; then
        # 经典安装（自行 git clone 的 ESP-IDF）：export.sh 可安全 source 并补齐 PATH。
        export IDF_PATH_FORCE=1
        # shellcheck disable=SC1090
        if . "${IDF_PATH}/export.sh" >/dev/null 2>&1; then
            IDF_MODE="python"
            IDF_PYTHON="$(command -v python || true)"
        fi
    fi
fi

[[ -n "${IDF_MODE}" ]] || die "未找到 ESP-IDF 环境。请先安装 IDF，或指定 IDF_ACTIVATE=/path/to/activate_idf_vX.Y.Z.sh"
[[ "${IDF_MODE}" == "cmd" || -n "${IDF_PATH:-}" ]] || die "IDF_PATH 未设置"
[[ "${IDF_MODE}" == "cmd" || -x "${IDF_PYTHON}" ]] || die "找不到 IDF 的 python 虚拟环境，请检查 IDF_PYTHON_ENV_PATH"

run_idf() {
    if [[ "${IDF_MODE}" == "cmd" ]]; then
        idf.py "$@"
    else
        "${IDF_PYTHON}" "${IDF_PATH}/tools/idf.py" "$@"
    fi
}

# ---------------------------------------------------------------------------
# 4. env 子命令：看清构建实际使用的工具，排查 "cmake was not found"
# ---------------------------------------------------------------------------
if [[ "${1:-}" == "env" ]]; then
    echo "调用方式        = ${IDF_MODE}"
    echo "IDF_PATH        = ${IDF_PATH:-<由 PATH 中的 idf.py 决定>}"
    echo "IDF_PYTHON_ENV  = ${IDF_PYTHON_ENV_PATH:-<未设置>}"
    if command -v cmake >/dev/null 2>&1; then
        echo "cmake           = $(command -v cmake)  ($(cmake --version | head -n 1))"
    else
        echo "cmake           = 未找到（这正是 'cmake was not found' 的原因）"
    fi
    if command -v ninja >/dev/null 2>&1; then
        echo "ninja           = $(command -v ninja)  ($(ninja --version))"
    else
        echo "ninja           = 未找到"
    fi
    echo "python          = $(command -v python3 || echo 未找到)"
    if [[ "${IDF_MODE}" == "cmd" ]]; then
        echo "idf.py          = $(command -v idf.py)"
    else
        echo "idf.py          = ${IDF_PYTHON} ${IDF_PATH}/tools/idf.py"
    fi
    run_idf --version
    exit 0
fi

# ---------------------------------------------------------------------------
# 5. 真正构建：默认 build，其余参数原样透传
# ---------------------------------------------------------------------------
cd "${SCRIPT_DIR}"
if [[ $# -eq 0 ]]; then
    set -- build
fi

echo "==> idf.py $*"
echo "    IDF_PATH=${IDF_PATH:-<PATH 中的 idf.py>}  cmake=$(command -v cmake || echo 未找到)"
run_idf "$@"
