#!/bin/bash
SDK_ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../../" &> /dev/null && pwd)
GCC_PATH="$(cat ${SDK_ROOT}/output/$(cat ${SDK_ROOT}/.last_conf | cut -d= -f2)/.config | grep BR2_TOOLCHAIN_EXTERNAL_PATH | cut -d\" -f2)"/bin
echo ${GCC_PATH}
echo "========================="
sysroot="$(realpath ${SDK_ROOT}/output/$(cat ${SDK_ROOT}/.last_conf | cut -d= -f2)/staging)"
export GCC_PATH
export sysroot

# clear
rm -rf out
mkdir out

k230_bin=`pwd`/k230_bin
rm -rf ${k230_bin}
mkdir -p ${k230_bin}

pushd out
cmake -DCMAKE_BUILD_TYPE=Release                \
      -DCMAKE_INSTALL_PREFIX=`pwd`               \
      -DCMAKE_C_COMPILER=${GCC_PATH}/riscv64-unknown-linux-gnu-gcc \
      -DCMAKE_CXX_COMPILER=${GCC_PATH}/riscv64-unknown-linux-gnu-g++ \
      ..
make -j && make install
popd

if [ -f out/bin/yolo.elf ]; then
      cp out/bin/yolo.elf ${k230_bin}
fi

cp -r utils/* ${k230_bin}

# kmodel/test.jpg are externalized (not tracked in git, see yolo.mk);
# pull them from the local dl/ cache (downloading if needed) so this
# script's output is complete
model_tarball_name=$(grep -oP 'YOLO_DATA_TARBALL\s*=\s*\K\S+' yolo.mk)
model_tarball="${SDK_ROOT}/dl/yolo/${model_tarball_name}"
model_url="https://download.kendryte.com/k230/downloads/dl/yolo/${model_tarball_name}"

if [ ! -f "${model_tarball}" ]; then
      echo "downloading ${model_tarball_name} from ${model_url}"
      mkdir -p "$(dirname "${model_tarball}")"
      curl -fL -o "${model_tarball}.tmp" "${model_url}" && mv "${model_tarball}.tmp" "${model_tarball}"
fi

if [ -f "${model_tarball}" ]; then
      expected_sha=$(grep "${model_tarball_name}" yolo.hash | awk '{print $2}')
      actual_sha=$(sha256sum "${model_tarball}" | awk '{print $1}')
      if [ "${actual_sha}" != "${expected_sha}" ]; then
            echo "error: sha256 mismatch for ${model_tarball}, removing" >&2
            rm -f "${model_tarball}"
      else
            tar -xf "${model_tarball}" -C ${k230_bin}
      fi
else
      echo "warning: ${model_tarball} not found, kmodel/test.jpg missing from ${k230_bin}"
fi

rm -rf out
