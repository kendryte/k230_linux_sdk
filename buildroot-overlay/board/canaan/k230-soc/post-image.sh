#!/bin/bash
set -e
BUILDROOT_PATH=$(pwd)
#BINARIES_DIR=/home/wangjianxin/k230_linux_sdk/output/k230_canmv_defconfig/images
UBOOT_BUILD_DIR=${BUILD_DIR}/uboot-2022.10
K230_SDK_ROOT=$(dirname $(dirname ${BASE_DIR}))
GENIMAGE_CFG_SD=$(dirname $(realpath "$0"))/genimage_cfg/genimage.cfg
GENIMAGE_CFG_NAND=$(dirname $(realpath "$0"))/genimage_cfg/genimage_nand.cfg
GENIMAGE_CFG_NOR=$(dirname $(realpath "$0"))/genimage_cfg/genimage_nor.cfg
GEN_KDIMG_PY=$(dirname $(realpath "$0"))/scripts/gen_kdimg.py
env_dir=$(dirname $(realpath "$0"))/env
CONF=$(basename ${BASE_DIR})



#放到post build
gz_file_add_ver()
{
	[ $# -lt 1 ] && return
	local f="$1"

	local sdk_ver="v0.0.0";
	local nncase_ver="2.9.0";
	local commit_id="xx";

	local sdk_ver_file="${K230_SDK_ROOT}/buildroot-overlay/board/canaan/k230-soc/rootfs_overlay/etc/version/release_version"
	local nncase_ver_file="${K230_SDK_ROOT}/output/${CONF}/build/libnncase/nncase/include/nncase/version.h"


	local storage="$(echo "$f" | sed -nE "s#[^-]*-([^\.]*).*#\1#p")"
	local ext="img.gz"
	case "$f" in
		*.kdimg.gz) ext="kdimg.gz" ;;
	esac

	if [ "${CONF}" = "k230_canmv_defconfig" ] ; then
		canaan_site_name="CanMV-K230_V1P0_P1";
	elif [ "${CONF}" = "k230_evb_defconfig" ] ; then
		canaan_site_name="EVB-K230";
	elif [ "${CONF}" = "k230_canmv_01studio_defconfig" ] ; then
		canaan_site_name="CanMV-K230_01studio";
	elif [ "${CONF}" = "k230_canmv_lckfb_defconfig" ] ; then
		canaan_site_name="CanMV-K230_LCKFB";
	elif [ "${CONF}" = "k230_canmv_v3_defconfig" ] ; then
		canaan_site_name="CanMV-K230_V3P0";
	elif [ "${CONF}" = "k230d_canmv_defconfig" ] ; then
		canaan_site_name="CanMV-K230D";
	elif [ "${CONF}" = "k230d_canmv_junroc_ai_cam_defconfig" ] ; then
		canaan_site_name="CanMV_K230D_JUNROC_AI_CAM";
	elif [ "${CONF}" = "k230d_canmv_lushanpi_lite_defconfig" ] ; then
		canaan_site_name="CanMV_K230D_LUSHANPI_LITE";
	else
		canaan_site_name="${CONF%%_defconfig}"	;
	fi



	sdk_ver=$(awk -F- '/^sdk:/ { print $1}' ${sdk_ver_file}  | cut -d: -f2 )
	commit_id=$(awk -F- '/^sdk:/ { print $6}' ${sdk_ver_file})

	if [ -e "${nncase_ver_file}" ]; then
		cat ${nncase_ver_file} | grep NNCASE_VERSION -w | cut -d\" -f 2 > /dev/null && \
			nncase_ver=$(cat ${nncase_ver_file} | grep NNCASE_VERSION -w | cut -d\" -f 2)
	fi
	final_img_name="${canaan_site_name}_linux_${sdk_ver}_nncase_v${nncase_ver}_${commit_id}_${storage}.${ext}"
	rm -rf  ${final_img_name}; ln -s  $f ${final_img_name};
}


#add_firmHead  xxx.bin  "-n"
#output fn_$1 fa_$1 fs_$1
add_firmHead()
{

	# $(UBOOT_BUILD_DIR)/tools/firmware_gen_no_securiy.py
	local filename="$1"
	#export PATH=\"${PATH#*host\/bin:}
	local firmware_gen="python3  ${UBOOT_BUILD_DIR}/tools/firmware_gen_no_securiy.py "

	if [ $# -ge 2 ]; then
		firmArgs="$2" #add k230 firmware head
		cp ${filename} ${filename}.t; ${firmware_gen}   -i ${filename}.t -o f${firmArgs##-}${filename} ${firmArgs};

	else
		#add k230 firmware head
		firmArgs="-n"; cp ${filename} ${filename}.t; ${firmware_gen}   -i ${filename}.t -o f${firmArgs##-}_${filename} ${firmArgs};
		if [ "${CONFIG_GEN_SECURITY_IMG}" = "y" ];then
			firmArgs="-s";cp ${filename} ${filename}.t;	 ${firmware_gen}   -i ${filename}.t -o f${firmArgs##-}_${filename} ${firmArgs};
			firmArgs="-a";cp ${filename} ${filename}.t;	${firmware_gen}   -i ${filename}.t -o f${firmArgs##-}_${filename} ${firmArgs};
		fi
	fi
	rm -rf  ${filename}.t

}

k230_gzip()
{
	local filename="$1"
	local k230_gzip_tool="${K230_SDK_ROOT}/tools/k230_priv_gzip "
	${k230_gzip_tool} -n8  -f -k ${filename}  ||   ${k230_gzip_tool} -n9 -f -k ${filename} ||  \
	${k230_gzip_tool} -n7 -f -k ${filename}   ||   ${k230_gzip_tool} -n6 -f -k ${filename} || \
	${k230_gzip_tool} -n5 -f -k ${filename}   ||   ${k230_gzip_tool} -n4 -f -k ${filename}
	set -e ;sed -i -e "1s/\x08/\x09/"  ${filename}.gz;
}

# "-O linux -T firmware  -a ${add} -e ${add} -n ${name}"
# "-n/-a/-s"
#file_gzip_ubootHead_firmHead ${quick_boot_cfg_data_file}  "-O linux -T firmware  -a ${add} -e ${add} -n ${name}"   "-n"
#output fn_ug_xx fa_ug_xx fs_ug_xx;
bin_gzip_ubootHead_firmHead()
{

	local mkimage="${UBOOT_BUILD_DIR}/tools/mkimage"
	local file_full_path="$1"
	local filename=$(basename ${file_full_path})
	local mkimgArgs="$2"
	local firmArgs="$3"

	#[ -f ${file_full_path} ] || (echo ${filename} >${file_full_path} )
	# cd  "${BUILD_DIR}/images/";
	[ "$(dirname ${file_full_path})" == "$(pwd)" ] || cp ${file_full_path} .

	k230_gzip ${filename}

	#add uboot head
	${mkimage} -A riscv -C gzip  ${mkimgArgs} -d ${filename}.gz  ug_${filename} # ${filename}.gzu;

	add_firmHead ug_${filename}
	rm -rf ${filename}  ${filename}.gz ug_${filename}
}
#K230_SDK_ROOT  UBOOT_BUILD_DIR
gen_uboot_bin()
{
	# if [ "${CONFIG_SUPPORT_RTSMART}" = "y" ] && [ "${CONFIG_SUPPORT_LINUX}" != "y" ]; then
    #     CONFIG_MEM_LINUX_SYS_BASE="${CONFIG_MEM_RTT_SYS_BASE}"
    # fi;
	#buildroot-overlay/boot/uboot/u-boot-2022.10-overlay/board/canaan/common/sdk_autoconf.h
	local CONFIG_MEM_LINUX_SYS_BASE=$(cat ${UBOOT_BUILD_DIR}/board/canaan/common/sdk_autoconf.h | grep CONFIG_MEM_LINUX_SYS_BASE | awk '{print $3}')
	mkdir -p "${BINARIES_DIR}/uboot"

	cd ${BINARIES_DIR}/uboot
	cp ${UBOOT_BUILD_DIR}/u-boot.bin  .
	cp ${UBOOT_BUILD_DIR}/spl/u-boot-spl.bin  .


	# "-O linux -T firmware  -a ${add} -e ${add} -n ${name}"
	# "-n/-a/-s"  "-n/-a/-s"
	#fn_ug_xxx
	bin_gzip_ubootHead_firmHead  $("pwd")/u-boot.bin   \
					"-O u-boot -T firmware  -a ${CONFIG_MEM_LINUX_SYS_BASE} -e ${CONFIG_MEM_LINUX_SYS_BASE} -n uboot"

	add_firmHead  u-boot-spl.bin #
	${UBOOT_BUILD_DIR}/tools/endian-swap.py   fn_u-boot-spl.bin  swap_fn_u-boot-spl.bin

	#rm -rf u-boot-spl.bin
}


#生成可用uboot引导的linux版本文件
gen_linux_bin ()
{
	local mkimage="${UBOOT_BUILD_DIR}/tools/mkimage"
	local first_dtb="$(basename "$(grep '^BR2_LINUX_KERNEL_CUSTOM_DTS_PATH=' ${BR2_CONFIG} | cut -d '"' -f2 | awk '{print $1}')" .dts).dtb"
	local CONFIG_MEM_LINUX_SYS_BASE=$(cat ${UBOOT_BUILD_DIR}/board/canaan/common/sdk_autoconf.h | grep CONFIG_MEM_LINUX_SYS_BASE | awk '{print $3}')

	grep -q "^BR2_CANAAN_GEN_SPI_NAND_IMG=y$" ${BR2_CONFIG} || grep -q "^BR2_CANAAN_GEN_SPI_NOR_IMG=y$" ${BR2_CONFIG} || return 0


	cd  "${BINARIES_DIR}/";

	# local LINUX_SRC_PATH="src/little/linux"
	# local LINUX_DTS_PATH="src/little/linux/arch/riscv/boot/dts/kendryte/${CONFIG_LINUX_DTB}.dts"

	# return ;
	# cd  "${BUILD_DIR}/images/little-core/" ;
	# cpp -nostdinc -I ${K230_SDK_ROOT}/${LINUX_SRC_PATH}/include -I ${K230_SDK_ROOT}/${LINUX_SRC_PATH}/arch  -undef -x assembler-with-cpp ${K230_SDK_ROOT}/${LINUX_DTS_PATH}  hw/k230.dts.txt


	# ROOTFS_BASE=`cat hw/k230.dts.txt | grep initrd-start | awk -F " " '{print $4}' | awk -F ">" '{print $1}'`
	# ROOTFS_SIZE=`ls -lt rootfs-final.cpio.gz | awk '{print $5}'`
	# ((ROOTFS_END= $ROOTFS_BASE + $ROOTFS_SIZE))
	# ROOTFS_END=`printf "0x%x" $ROOTFS_END`
	# sed -i "s/linux,initrd-end = <0x0 .*/linux,initrd-end = <0x0 $ROOTFS_END>;/g" hw/k230.dts.txt

	# ${LINUX_BUILD_DIR}/scripts/dtc/dtc -I dts -q -O dtb hw/k230.dts.txt  >k230.dtb;
	rm -rf k.dtb; ln -s ${first_dtb} k.dtb
	k230_gzip fw_payload.bin;
	echo a>rd;
	${mkimage} -A riscv -O linux -T multi -C gzip -a ${CONFIG_MEM_LINUX_SYS_BASE} -e ${CONFIG_MEM_LINUX_SYS_BASE} -n linux -d fw_payload.bin.gz:rd:k.dtb  ulinux.bin;

	add_firmHead  ulinux.bin
	mv fn_ulinux.bin  linux_system.bin
	[ -f fa_ulinux.bin ] && mv fa_ulinux.bin  linux_system_aes.bin
	[ -f fs_ulinux.bin ] && mv fs_ulinux.bin  linux_system_sm.bin
	rm -rf rd;
}




#生成sd卡/nand/nor镜像文件
#--$1--cfg
#--$2 image name
#--$3 (可选) kdimg board-info 后缀，给了就把 $2 包成 kdimg 格式输出，
#     不再保留裸 raw image 的 .img.gz（只有 NAND 需要 kburn 工具烧录用的 kdimg）
gen_image()
{
	#set -x;

	local genimage="genimage "
	local cfg="$1" ; #"genimage-sdcard.cfg"
	local image_name="$2"; #"sysimage-sdcard.img"
	local kdimg_board_info="$3"
	cd  "${BINARIES_DIR}/";

	[ -z "${rootfs_ext4_file}" ] ||  cp  ${rootfs_ext4_file}  rootfs.ext4;

	GENIMAGE_TMP="genimage.tmp" ;	rm -rf "${GENIMAGE_TMP}";
	${genimage}   	--rootpath "${TARGET_DIR}"  --tmppath "${GENIMAGE_TMP}"    \
					--inputpath "$(pwd)"  	--outputpath "$(pwd)"	--config "${cfg}"

	rm -rf "${GENIMAGE_TMP}"

	if [ -n "${kdimg_board_info}" ]; then
		local kdimg_name="${image_name%.img}.kdimg"
		# NAND has bad blocks; wrap it for the USB kburn-protocol flashing tools
		# (k230_flash/k230_flash_py/K230BurningTool), which skip them properly,
		# unlike a single tftp+mtd-write blob. NOR has no bad blocks, so it
		# keeps the existing tftp+sf flow.
		python3 "${GEN_KDIMG_PY}" --raw-image "${image_name}" --out "${kdimg_name}" \
			--board-info "${kdimg_board_info}" --genimage-cfg "${cfg}" --image-name "${image_name}"
		rm -f "${image_name}"
		gzip -k -f "${kdimg_name}"
		chmod a+rw "${kdimg_name}" "${kdimg_name}.gz"
		gz_file_add_ver "${kdimg_name}.gz"
	else
		gzip -k -f ${image_name}
		chmod a+rw ${image_name} ${image_name}.gz;

		gz_file_add_ver ${image_name}.gz
	fi
}

gen_env_bin()
{
	local mkenvimage="${UBOOT_BUILD_DIR}/tools/mkenvimage"

	cd  "${BINARIES_DIR}/";
	local default_env_file=${env_dir}/default.env;
	local nand_default_env_file=${env_dir}/default_nand.env;
	local nor_default_env_file=${env_dir}/default_nor.env;

	if [ ${CONF} == "k230d_canmv_ilp32_defconfig" ] || [ ${CONF} == "BPI-CanMV-K230D-Zero_ilp32_defconfig" ]; then
		sed -i 's/^bootcmd=.*$/bootcmd=run bnuttx;run blinuxilp32;/g' ${default_env_file}
	else
		sed -i 's/^bootcmd=.*$/bootcmd=run blinux;/g' ${default_env_file}
	fi
	${mkenvimage} -s 0x2000 -o uboot/env.env  ${default_env_file}
	${mkenvimage} -s 0x2000 -o uboot/nand_env.env  ${nand_default_env_file}
	${mkenvimage} -s 0x2000 -o uboot/nor_env.env  ${nor_default_env_file}
}
gen_boot_ext4_copy_dtb()
{
	cd  "${BINARIES_DIR}/boot";
	rm -rf *.dtb
	cp ../*.dtb .;

	# Every board ships one primary dtb - the first .dts entry in
	# BR2_LINUX_KERNEL_CUSTOM_DTS_PATH (any variant dtbs like -4lane come
	# after it). U-Boot's ft_board_setup() patches the display nodes in it
	# at boot instead of picking between a separate lcd/hdmi dtb pair.
	# k.dtb is a symlink to it, so U-Boot can just "ext4load .../k.dtb"
	# directly instead of reading a name out of a file and loading that by
	# a second, separate path.
	local first_dtb="$(basename "$(grep '^BR2_LINUX_KERNEL_CUSTOM_DTS_PATH=' ${BR2_CONFIG} | cut -d '"' -f2 | awk '{print $1}')" .dts).dtb"
	ln -sf  "${first_dtb}"  k.dtb;

	cd  -;
}
gen_boot_ext4()
{
	local default_env_file=${env_dir}/default.env;
	local logo=$(grep CONFIG_K230_BARE_DISP_LOGO_PATH ${UBOOT_BUILD_DIR}/.config  | cut -d '"' -f2 |  sed 's/\.png$/.yuv/')

	cd  "${BINARIES_DIR}/";
	rm -rf boot; mkdir -p boot;
	gen_boot_ext4_copy_dtb

	if [ ${CONF} == "k230d_canmv_ilp32_defconfig" ] || [ ${CONF} == "BPI-CanMV-K230D-Zero_ilp32_defconfig" ] ; then
		cp ${K230_SDK_ROOT}/buildroot-overlay/board/canaan/k230-soc/rootfs_overlay/boot/nuttx-7000000-uart2.bin  boot/;
		sed -i 's/^bootcmd=.*$/bootcmd=run bnuttx;run blinuxilp32;/g' ${default_env_file}
	fi

	cp Image boot/;
	[ ! -f "Image_ilp32" ] ||  cp Image_ilp32 boot/;

	[ -z "${logo}" ]  ||  cp ${BUILDROOT_PATH}/${logo} boot/logo.yuv;
	#cd boot; rm -rf k.dtb;ln -s ${first_dtb} k.dtb; cd -;
	${UBOOT_BUILD_DIR}/tools/mkimage -A riscv -O linux -T kernel -C none -a 0 -e 0 -n linux -d ${BINARIES_DIR}/fw_jump.bin  boot/fw_jump_add_uboot_head.bin
	rm -rf boot.ext4 ;fakeroot mkfs.ext4 -d boot  -r 1 -N 0 -m 1 -L "boot" -O ^64bit boot.ext4 80M
}
gen_deb_packages_gz()
{
	cd  "${BINARIES_DIR}/deb/";
	rm -rf  Packages.gz;dpkg-scanpackages . /dev/null | gzip -9c > Packages.gz
	cd -;
}
#手动指定要从rootfs里删掉的大文件(相对TARGET_DIR的路径)
LARGE_FILE_LIST=(
	"usr/lib/libavcodec.so.58.134.100"
	"root/app/face_detect/face_detect.elf"
	"usr/lib/libpython3.13.so.1.0"
	"usr/lib/python3.13/site-packages/nncaseruntime/_nncaseruntime_k230.cpython-313-riscv64-linux-gnu.so"
	"root/app/ai2d_kpu/ai2d_kpu.elf"
	"usr/lib/libopencv_dnn.so.4.10.0"
	# "usr/lib/libcrypto.so.3" 不能删除
	"usr/bin/perl"
	"usr/lib/libavfilter.so.7.110.100"
	"usr/lib/python3.13/site-packages/numpy/core/_multiarray_umath.cpython-313-riscv64-linux-gnu.so"
	"usr/lib/libprotobuf.so.29.3.0"
	"usr/lib/libopencv_imgproc.so.4.10.0"
	"usr/lib/python3.13/site-packages/cv2/python-3.13/cv2.cpython-313-riscv64-linux-gnu.so"
	"root/app/ai2d_kpu/test.kmodel"
	"usr/lib/libavformat.so.58.76.100"
	"lib/modules/6.6.36/kernel/fs/btrfs/btrfs.ko"
	"usr/lib/libopencv_core.so.4.10.0"
	"root/app/ai2d_kpu/ai2d_input.bin"
	"usr/lib/python3.13/ensurepip/_bundled/pip-25.0.1-py3-none-any.whl"
	"root/app/camera_webrtc_demo"
	"usr/bin/radix2-big-64k"
	"lib/libasan.so.8"
	"usr/lib/python3.13/site-packages/numpy/linalg/_umath_linalg.cpython-313-riscv64-linux-gnu.so"
	"usr/lib/libsqlite3.so.0.8.6"
	"usr/lib/python3.13/site-packages/numpy/linalg/lapack_lite.cpython-313-riscv64-linux-gnu.so"
	"usr/lib/libliveMedia.so.94.0.1"
	"usr/lib/libwebrtc-audio-processing-1.so.3"
	"lib/modules/6.6.36/kernel/net/bluetooth/bluetooth.ko"

	#--- perl 解释器已经删了(usr/bin/perl),下面这整棵树留着也跑不了,直接整目录删 ---
	"usr/lib/perl5"

	#--- python 打包/构建工具链,目标板运行时不需要 ---
	"usr/lib/python3.13/site-packages/pip"
	"usr/lib/python3.13/site-packages/pip-25.0.dist-info"
	"usr/lib/python3.13/site-packages/setuptools"
	"usr/lib/python3.13/site-packages/setuptools-75.8.0.dist-info"
	"usr/lib/python3.13/site-packages/pkg_resources"
	"usr/lib/python3.13/site-packages/_distutils_hack"
	"usr/lib/python3.13/site-packages/distutils-precedence.pth"

	#--- numpy 自带的单测/过时构建子模块,运行时不需要 ---
	"usr/lib/python3.13/site-packages/numpy/core/tests"
	"usr/lib/python3.13/site-packages/numpy/lib/tests"
	"usr/lib/python3.13/site-packages/numpy/distutils"
)

delet_large_file()
{
	local f
	for f in "${LARGE_FILE_LIST[@]}"; do
		local target="${TARGET_DIR}/${f}"
		if [ -e "${target}" ]; then
			rm -rf "${target}"
		else
			: #echo "delet_large_file: not found, skip: ${target}"
		fi
	done

	#python编译缓存,运行时会自动重新生成,不需要打包进rootfs
	find "${TARGET_DIR}/usr/lib/python3.13" -type d -name '__pycache__' -exec rm -rf {} + 2>/dev/null || true
}

#NOR 只有12M给rootfs(ubifs),只保留能启动到shell的最小系统.
#这里按目录/通配删大块,剩下没人引用的共享库由 nor_prune_unused_libs 自动清掉.
NOR_PRUNE_LIST=(
	"boot/*"
	"root/app"
	"usr/lib/python3.13" "usr/lib/libpython3*"
	"usr/lib/perl5" "usr/bin/perl"
	"lib/modules/*/kernel" "lib/modules/*/updates"
	"etc/firmware" "etc/vvcam"

	#--- 多媒体/AI/demo ---
	"usr/bin/isp_media_server" "etc/init.d/S31canaan_isp"
	"usr/bin/vo_init" "usr/bin/rtsp_display*" "usr/bin/audio_rec_play" "usr/bin/audio_demo" "usr/bin/aserver"
	"usr/bin/ffmpeg" "usr/bin/mvx_*" "usr/bin/cec-*" "usr/bin/v4l2-*" "usr/sbin/v4l2-dbg" "usr/bin/rds-ctl"
	"usr/bin/ir-keytable" "usr/bin/audio.pcm" "usr/bin/radix2-*" "usr/bin/sqlite3" "usr/bin/pcre2*"

	#--- openssh(用串口/telnet),adb/mtp,目标板上的 mkfs.ubifs:这些是 libcrypto 的唯一用户 ---
	"usr/bin/ssh*" "usr/bin/scp" "usr/bin/sftp" "usr/sbin/sshd" "usr/libexec/ssh*" "usr/libexec/sshd*"
	"usr/libexec/sftp-server" "etc/ssh" "etc/init.d/S50sshd"
	"usr/bin/adbd" "usr/sbin/umtprd" "etc/init.d/S41adb_mtp"
	"usr/sbin/mkfs.ubifs"
	"usr/lib/ossl-modules" "usr/lib/engines-3"

	#--- glib 命令行工具 ---
	"usr/bin/gapplication" "usr/bin/gdbus" "usr/bin/gio" "usr/bin/gio-querymodules"
	"usr/bin/gresource" "usr/bin/gsettings" "usr/bin/gi-*" "usr/lib/girepository-1.0"

	#--- usr/share 里只保留 udhcpc 脚本等小东西 ---
	"usr/share/alsa" "usr/share/ffmpeg" "usr/share/gettext" "usr/share/glib-2.0" "usr/share/licenses"
	"usr/share/locale" "usr/share/openal" "usr/share/opencv4"
)

#glibc/libgcc 运行时(含 dlopen 的 nss 等)不参与裁剪
NOR_KEEP_LIB_RE='^(ld-linux|libc[-.]|libm[-.]|libdl[-.]|librt[-.]|libpthread[-.]|libresolv[-.]|libnss_|libnsl[-.]|libanl[-.]|libutil[-.]|libcrypt-|libcrypt\.so\.1|libthread_db|libgcc_s)'

_nor_is_elf()
{
	[ "$(head -c4 "$1" 2>/dev/null | od -An -tx1 | tr -d ' \n')" = "7f454c46" ]
}

_nor_needed()
{
	${NOR_READELF} -d "$1" 2>/dev/null | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'
}

#在 /lib /usr/lib 里找 soname,输出真实路径
_nor_find_lib()
{
	local d
	for d in "${TARGET_DIR}/lib" "${TARGET_DIR}/usr/lib"; do
		if [ -e "$d/$1" ]; then
			realpath "$d/$1"
			return 0
		fi
	done
	return 1
}

#1. 删掉依赖库已被删、无法运行的 ELF(循环,删一个库可能连带别的);
#2. /lib /usr/lib 下的共享库(glibc 除外)如果没有任何剩余 ELF 通过 NEEDED 引用,删掉.
nor_prune_unused_libs()
{
	local f n real d changed=1
	local -A is_cand=() keep=()
	local elfs=() cands=() queue=()

	NOR_READELF=$(ls ${HOST_DIR}/bin/*-readelf 2>/dev/null | head -1)
	[ -n "${NOR_READELF}" ] || NOR_READELF=readelf

	while IFS= read -r -d '' f; do
		_nor_is_elf "$f" && elfs+=("$f")
	done < <(find "${TARGET_DIR}" -xdev -type f -print0)

	while [ ${changed} = 1 ]; do
		changed=0
		for f in "${elfs[@]}"; do
			[ -e "$f" ] || continue
			for n in $(_nor_needed "$f"); do
				if ! _nor_find_lib "$n" >/dev/null; then
					echo "nor prune: ${f#${TARGET_DIR}/} (needs missing $n)"
					rm -f "$f"; changed=1; break
				fi
			done
		done
	done

	for f in "${elfs[@]}"; do
		[ -e "$f" ] || continue
		d=$(dirname "$f")
		[ "$d" = "${TARGET_DIR}/lib" ] || [ "$d" = "${TARGET_DIR}/usr/lib" ] || continue
		case "$(basename "$f")" in *.so*) ;; *) continue;; esac
		basename "$f" | grep -Eq "${NOR_KEEP_LIB_RE}" && continue
		is_cand["$f"]=1; cands+=("$f")
	done

	for f in "${elfs[@]}"; do
		[ -e "$f" ] && [ -z "${is_cand[$f]}" ] && queue+=("$f")
	done
	while [ ${#queue[@]} -gt 0 ]; do
		f="${queue[-1]}"; unset 'queue[-1]'
		for n in $(_nor_needed "$f"); do
			real=$(_nor_find_lib "$n") || continue
			if [ -n "${is_cand[$real]}" ] && [ -z "${keep[$real]}" ]; then
				keep["$real"]=1; queue+=("$real")
			fi
		done
	done

	for f in "${cands[@]}"; do
		[ -n "${keep[$f]}" ] || rm -f "$f"
	done
	find "${TARGET_DIR}/lib" "${TARGET_DIR}/usr/lib" -maxdepth 1 -xtype l -delete
}

nor_rootfs_prune()
{
	local p
	[ -n "${TARGET_DIR}" ] && [ -d "${TARGET_DIR}/usr" ] || { echo "bad TARGET_DIR"; return 1; }

	delet_large_file
	for p in "${NOR_PRUNE_LIST[@]}"; do
		rm -rf ${TARGET_DIR}/${p}
	done

	#NOR 上 u-boot env 在 mtd2(nand 是 mtd4)
	sed -i 's#/dev/mtd4 #/dev/mtd2 #' ${TARGET_DIR}/etc/init.d/S00resizemmc

	nor_prune_unused_libs
}
gen_sys_img()
{
	rm -rf ${BINARIES_DIR}/*.img.gz  ${BINARIES_DIR}/sysimage*.img  ${BINARIES_DIR}/sysimage*.kdimg  ${BINARIES_DIR}/sysimage*.kdimg.gz;
	if grep -q "^BR2_CANAAN_GEN_MMC_IMG=y$" ${BR2_CONFIG}; then
		gen_image ${GENIMAGE_CFG_SD}   sysimage-sdcard.img
	fi
	rm -rf ${TARGET_DIR}/../target_*;

	if grep -q "^BR2_CANAAN_GEN_SPI_NAND_IMG=y$" ${BR2_CONFIG}; then
		rm -rf ${BINARIES_DIR}/../target_bak; cp -r  ${TARGET_DIR}/ ${BINARIES_DIR}/../target_bak;
		rm -rf ${TARGET_DIR}/boot/*;
		delet_large_file
		#cp -r  ${BINARIES_DIR}/boot/*  ${TARGET_DIR}/boot/;
		gen_image ${GENIMAGE_CFG_NAND}  sysimage-nand.img  "${CONF}_spinand"
		cp -r  ${TARGET_DIR}/ ${BINARIES_DIR}/../target_nand;
		rm -rf ${TARGET_DIR}; mv ${BINARIES_DIR}/../target_bak  ${TARGET_DIR};

	fi

	if grep -q "^BR2_CANAAN_GEN_SPI_NOR_IMG=y$" ${BR2_CONFIG}; then
		rm -rf ${BINARIES_DIR}/../target_bak; cp -a  ${TARGET_DIR}/ ${BINARIES_DIR}/../target_bak;
		nor_rootfs_prune
		gen_image ${GENIMAGE_CFG_NOR}  sysimage-spinor32m.img
		cp -a  ${TARGET_DIR}/ ${BINARIES_DIR}/../target_nor;
		rm -rf ${TARGET_DIR}; mv ${BINARIES_DIR}/../target_bak  ${TARGET_DIR};
	fi
}

gen_uboot_bin
gen_env_bin
gen_linux_bin;
gen_boot_ext4
#gen_deb_packages_gz
gen_sys_img
#从nand启动；从nor启动；环境变量配置；
#修改下默认环境变量，bootargs；
#
