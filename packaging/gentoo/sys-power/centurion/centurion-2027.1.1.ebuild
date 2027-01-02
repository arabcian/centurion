# Copyright 2026 Gentoo Authors
# Distributed under the terms of the GNU General Public License v2

EAPI=8

# README: Rust >= 1.89 (centurion-cpustress: AVX-512 intrinsics; cargo.eclass raises this to the oldest slot in tree).
RUST_MIN_VER="1.89.0"

# Clang is an explicit compiler choice; PGO training currently uses llvm-profdata.
LLVM_COMPAT=( {20..23} )
LLVM_OPTIONAL=1

inherit cargo cmake flag-o-matic linux-info llvm-r2 optfeature systemd toolchain-funcs udev xdg

DESCRIPTION="Power profile, firmware and CPU/GPU curve tuning for Lenovo Legion laptops"
HOMEPAGE="https://github.com/arabcian/centurion"

if [[ ${PV} == *9999* ]]; then
	inherit git-r3
	EGIT_REPO_URI="https://github.com/arabcian/centurion.git"
	# Follows with each release; sys-power/centurion-dev builds the dev branch.
	EGIT_BRANCH="stable"
else
	# The release files still carry the earlier name. The crates are in the tarball (vendor/).
	MY_P="centurion-experimental-${PV}"
	SRC_URI="https://github.com/arabcian/centurion/releases/download/v${PV}/${MY_P}.tar.xz"
	S="${WORKDIR}/${MY_P}"
	KEYWORDS="~amd64"
fi

LICENSE="GPL-3+"
# Dependent crate licenses
LICENSE+=" Apache-2.0 CC0-1.0 ISC MIT Unicode-3.0"
# Bundled heading fonts
LICENSE+=" OFL-1.1"
SLOT="0"
IUSE="acpi-call backup clang diagnostics kde lto mqtt +netguard nettools nvidia pgo ryzen-smu screencast sensors test vulkan X +xkb"
REQUIRED_USE="
	clang? ( ${LLVM_REQUIRED_USE} )
	pgo? ( clang )
"
RESTRICT="!test? ( test )"

DEPEND="
	dev-qt/qtbase:6[dbus,gui,network,widgets]
	dev-qt/qtsvg:6
	kde? ( >=kde-plasma/layer-shell-qt-6.6:6 )
	screencast? ( >=media-video/pipewire-0.3.40:= )
	xkb? (
		dev-libs/wayland
		x11-libs/libxkbcommon
	)
"
# Optional tools from the Gentoo repository are USE flags; the program finds them at
# runtime and works without them. Tools that only other overlays carry (zenpower3,
# zenergy, wlr-randr, brightnessctl, MangoHud) are used when installed: see pkg_postinst.
RDEPEND="
	${DEPEND}
	sys-auth/polkit
	acpi-call? ( sys-power/acpi_call )
	backup? (
		app-arch/pigz
		app-arch/zstd
		app-crypt/age
	)
	diagnostics? (
		dev-util/vulkan-tools
		sys-apps/dmidecode
		sys-apps/fwupd
		sys-apps/memtester
		sys-apps/nvme-cli
		sys-apps/pciutils
		sys-apps/smartmontools
		sys-apps/usbutils
		sys-boot/mokutil
		sys-power/cpupower
		sys-process/numactl
		x11-apps/mesa-progs
	)
	kde? ( kde-plasma/libkscreen )
	mqtt? ( app-misc/mosquitto )
	netguard? ( net-firewall/nftables )
	nettools? (
		net-analyzer/traceroute
		net-misc/whois
		net-wireless/iw
		sys-apps/ethtool
	)
	nvidia? ( x11-drivers/nvidia-drivers )
	ryzen-smu? ( >=app-admin/ryzen_smu-0.4.2_p20261218 )
	sensors? ( sys-apps/lm-sensors )
	vulkan? ( media-libs/vulkan-loader )
	X? (
		x11-apps/setxkbmap
		x11-apps/xrandr
	)
"
BDEPEND="
	dev-qt/qttools:6[linguist]
	clang? ( $(llvm_gen_dep '
		llvm-core/clang:${LLVM_SLOT}
		llvm-core/lld:${LLVM_SLOT}
		llvm-core/llvm:${LLVM_SLOT}
		pgo? ( llvm-runtimes/compiler-rt-sanitizers:${LLVM_SLOT}[profile] )
	') )
	screencast? ( virtual/pkgconfig )
	xkb? ( virtual/pkgconfig )
	test? ( sys-apps/dbus )
"

# The GUI lives in gui/; the Rust helpers are a cargo workspace in ${S}.
CMAKE_USE_DIR="${S}/gui"

pkg_setup() {
	# Warnings only. /dev/cpu/*/msr: the CPU Curve live readings (power, clocks) and
	# the Intel undervolt read and write model-specific registers through it.
	CONFIG_CHECK="~X86_MSR"
	ERROR_X86_MSR="CONFIG_X86_MSR is not set: CPU Curve live readings and Intel undervolt need /dev/cpu/*/msr"
	# Health -> Network (centurion-netguard).
	use netguard && CONFIG_CHECK+=" ~NETFILTER_NETLINK_QUEUE ~NF_TABLES ~NF_TABLES_INET ~NFT_QUEUE
		~NF_CONNTRACK ~NFT_CT ~INET_DIAG ~INET_TCP_DIAG ~INET_UDP_DIAG ~INET_DIAG_DESTROY"
	linux-info_pkg_setup
	# Puts the chosen LLVM slot first in PATH.
	if use clang; then
		llvm-r2_pkg_setup
	fi
	# linux-info's exported pkg_setup would otherwise shadow rust's.
	rust_pkg_setup
}

src_unpack() {
	if [[ ${PV} == *9999* ]]; then
		git-r3_src_unpack
		pushd "${S}" > /dev/null || die
		cargo_live_src_unpack
		popd > /dev/null || die
	else
		cargo_src_unpack
	fi
}

src_prepare() {
	cmake_src_prepare
}

src_configure() {
	# CMake/Cargo own LTO; do not also inject global native -flto flags.
	filter-lto
	if use clang; then
		einfo "USE=clang: building with clang ${LLVM_SLOT} and lld"
		export AR=llvm-ar NM=llvm-nm RANLIB=llvm-ranlib
		export CC="${CHOST}-clang-${LLVM_SLOT}" CXX="${CHOST}-clang++-${LLVM_SLOT}"
		filter-flags '-fuse-ld=*'
		strip-unsupported-flags
		append-ldflags -fuse-ld=lld
	elif ! tc-is-gcc; then
		einfo "USE=-clang: building with GCC"
		export AR="${CHOST}-gcc-ar" NM="${CHOST}-gcc-nm" RANLIB="${CHOST}-gcc-ranlib"
		export CC="${CHOST}-gcc" CXX="${CHOST}-g++"
		filter-flags '-fuse-ld=*'
		strip-unsupported-flags
	fi
	tc-export CC CXX AR NM RANLIB

	# GCC's LTO objects are not supported by mold; use the GNU linker.
	if use lto && ! use clang; then
		filter-flags '-fuse-ld=*'
		append-ldflags -fuse-ld=bfd
	fi

	cargo_src_configure --frozen

	# Portable build: no -march=native (that comes from the user's *FLAGS).
	# CENTURION_HELPER_DIR must match the polkit exec.path.
	local mycmakeargs=(
		-DCENTURION_HELPER_DIR="${EPREFIX}/usr/libexec/${PN}"
		-DCENTURION_NATIVE=OFF
		-DCENTURION_LTO=$(usex lto)
		-DCENTURION_PGO=$(usev pgo use)
		-DCENTURION_PGO_DIR="${WORKDIR}/pgo-profile"
		-DCENTURION_XKB=$(usex xkb)
		-DCENTURION_PIPEWIRE=$(usex screencast)
		$(cmake_use_find_package kde LayerShellQt)
		# Only a fallback for the capture above: never pick it up by accident.
		-DCMAKE_DISABLE_FIND_PACKAGE_Qt6Multimedia=ON
		-DCENTURION_BUILD_TESTS=$(usex test)
	)
	if use clang; then
		# CMake looks for ${CHOST}-llvm-ar next to ${CHOST}-clang++, finds none and
		# then turns LTO off with only a warning.
		mycmakeargs+=(
			-DCMAKE_CXX_COMPILER_AR="$(type -P llvm-ar)"
			-DCMAKE_CXX_COMPILER_RANLIB="$(type -P llvm-ranlib)"
		)
	fi
	cmake_src_configure

	if use pgo; then
		# Instrumented GUI for the training run, in its own build dir.
		mycmakeargs+=(
			-DCENTURION_PGO=generate
			-DCENTURION_BUILD_TESTS=OFF
		)
		BUILD_DIR="${WORKDIR}/${P}_pgo" cmake_src_configure
	fi
}

src_compile() {
	# Cargo.toml strips release binaries; leave that to portage.
	export CARGO_PROFILE_RELEASE_STRIP=false
	# Cargo.toml defaults to fat LTO outside Gentoo; honor USE=-lto here.
	export CARGO_PROFILE_RELEASE_LTO=$(usex lto fat off)
	cargo_src_compile

	if use pgo; then
		BUILD_DIR="${WORKDIR}/${P}_pgo" cmake_src_compile

		# Same training run as install.sh: offscreen, every tab, private
		# HOME and runtime dir; the GUI keeps every root helper off while
		# CENTURION_PGO_TRAIN is set and quits by itself.
		local rt="${T}/pgo-train"
		mkdir -p "${rt}"/{home,run} || die
		chmod 700 "${rt}"/run || die
		# Thread names (pthread_setname_np) of the GUI and the tools it
		# runs, e.g. nvidia-smi.
		addpredict /proc/self/task
		einfo "PGO training run (offscreen, every tab) ..."
		env QT_QPA_PLATFORM=offscreen XDG_RUNTIME_DIR="${rt}/run" HOME="${rt}/home" \
			XDG_CONFIG_HOME="${rt}/home/.config" XDG_CACHE_HOME="${rt}/home/.cache" \
			XDG_DATA_HOME="${rt}/home/.local/share" \
			XDG_STATE_HOME="${rt}/home/.local/state" CENTURION_PGO_TRAIN=5 \
			timeout 180 "${WORKDIR}/${P}_pgo"/centurion >/dev/null 2>&1 \
			|| ewarn "PGO training run exited with status $?"

		local prof="${WORKDIR}/pgo-profile"
		[[ -n $(find "${prof}" -name '*.profraw' 2>/dev/null) ]] \
			|| die "PGO training produced no profile; rebuild with USE=-pgo"
		llvm-profdata merge -o "${prof}"/default.profdata "${prof}"/*.profraw \
			|| die "llvm-profdata merge failed"
	fi

	cmake_src_compile
}

src_test() {
	# If installed, prefer the software Vulkan ICD over sandboxed hardware drivers.
	# No software ICD is required for the ordinary package test suite.
	if [[ -z ${VK_DRIVER_FILES} && -z ${VK_ICD_FILENAMES} ]]; then
		local icd
		for icd in "${BROOT}"/usr/share/vulkan/icd.d/lvp_icd*.json; do
			[[ -f ${icd} ]] || continue
			local -x VK_DRIVER_FILES="${VK_DRIVER_FILES:+${VK_DRIVER_FILES}:}${icd}"
		done
	fi
	# In a folder of their own and without LTO: fat LTO for every test program
	# takes longer than the package itself.
	CARGO_TARGET_DIR="${S}/target/tests" CARGO_PROFILE_RELEASE_LTO=off CARGO_PROFILE_RELEASE_CODEGEN_UNITS=16 \
		cargo_src_test
	# The GUI tests create a QApplication.
	local -x QT_QPA_PLATFORM=offscreen
	cmake_src_test
}

src_install() {
	local libexec="${EPREFIX}/usr/libexec/${PN}"
	local r="$(cargo_target_dir)"

	_centurion_subst() {
		sed -e "s|@BINDIR@|${EPREFIX}/usr/bin|g" \
			-e "s|@LIBEXEC@|${libexec}|g" "${1}" > "${2}" || die
	}

	exeinto /usr/libexec/${PN}
	doexe "${r}"/{legion-profile-helper,fwattr-helper,ryzen-co-helper,tune-helper,tune-profile-helper,intel-uv-helper,legion-gpu-helper,legion-firmware-helper,lighting-helper,amdgpu-helper,nvcurve-sensors,legion-ec-sensors,health-reader,centurion-boot-guard,backup-helper,sysadmin-helper,sysadmin-config-helper,tune-admin-helper}
	use netguard && doexe "${r}"/netguard-helper
	exeopts -m0700
	doexe "${r}"/nvcurve-root-helper
	exeopts -m0755
	dobin "${r}"/{nvcurve,centurion-gamemode,centurion-intel-uv,centurion-autotune,centurion-calibrate,centurion-display,centurion-export,centurion-cooltest,centurion-gpustress,centurion-cpustress}
	use netguard && dobin "${r}"/centurion-netguard
	_centurion_subst packaging/centurion-safe-mode "${T}"/centurion-safe-mode
	dobin "${T}"/centurion-safe-mode packaging/centurion-purge
	# Hardware report: the script and the monitor it starts stay side by side.
	exeinto /usr/libexec/centurion/collect
	doexe lpm-collect.sh centurion-monitor.py
	_centurion_subst packaging/centurion-collect "${T}"/centurion-collect
	dobin "${T}"/centurion-collect

	cmake_src_install

	# polkit: action policy + allowlist rules. The rules go under /usr/share
	# (as on Arch/Fedora): a copy in /etc/polkit-1/rules.d overrides them.
	_centurion_subst packaging/polkit/com.centurion.policy "${T}"/com.centurion.policy
	_centurion_subst packaging/polkit/49-centurion.rules "${T}"/49-centurion.rules
	insinto /usr/share/polkit-1/actions
	doins "${T}"/com.centurion.policy
	insinto /usr/share/polkit-1/rules.d
	doins "${T}"/49-centurion.rules

	insinto /etc/logrotate.d
	newins packaging/logrotate/centurion centurion

	local s services=( nvcurve-autoload centurion-tune centurion-intel-uv centurion-intel-uv-daemon
		centurion-boot-guard centurion-calibrate-boot )
	use netguard && services+=( centurion-netguard )
	for s in "${services[@]}"; do
		_centurion_subst packaging/openrc/${s} "${T}"/${s}.initd
		newinitd "${T}"/${s}.initd ${s}
		_centurion_subst packaging/systemd/${s}.service "${T}"/${s}.service
		systemd_dounit "${T}"/${s}.service
	done

	# Sleep hooks: Intel undervolt resume (elogind; systemd uses the unit's
	# sleep targets) and the per-sleep log for Health -> Sleep.
	_centurion_subst packaging/sleep/centurion-intel-uv "${T}"/50-centurion-intel-uv
	exeinto /usr/lib/elogind/system-sleep
	doexe "${T}"/50-centurion-intel-uv
	_centurion_subst packaging/sleep/centurion-amdgpu "${T}"/centurion-amdgpu
	newexe "${T}"/centurion-amdgpu 60-centurion-amdgpu
	newexe packaging/sleep/centurion-sleep-log 40-centurion-sleep-log
	: "$(systemd_get_sleepdir)"
	exeinto "${_#"${EPREFIX}"}"
	doexe packaging/sleep/centurion-sleep-log
	doexe "${T}"/centurion-amdgpu

	_centurion_subst packaging/udev/90-centurion-dgpu.rules "${T}"/90-centurion-dgpu.rules
	udev_dorules "${T}"/90-centurion-dgpu.rules

	keepdir /etc/nvcurve/profiles

	dodoc README.md NOTICE DISCLAIMER.md docs/{HANDBOOK,TUTORIAL,TUTORIAL_TR,TECHNICAL,AUTOTUNE,AUTOTUNE_ESTIMATES,HEALTH_CENTER_FEATURES,HEALTH_DIAGNOSTICS,RYZEN_TRIALS}.md
}

pkg_prerm() {
	# Removal (not upgrade): put every tuned value back while the helper is
	# still there (same as uninstall.sh and the Arch/Fedora packages).
	if [[ -z ${REPLACED_BY_VERSION} && -z ${ROOT} ]]; then
		printf '%s' '{"op":"restore"}' \
			| "${EPREFIX}"/usr/libexec/${PN}/tune-helper >/dev/null 2>&1 \
			|| ewarn "tune restore failed; some knobs may stay changed until reboot"
		# Health > Misc settings have a record of their own.
		if [[ -e ${EPREFIX}/var/lib/centurion/testing-changes.json ]]; then
			printf '%s' '{"op":"testing_restore","all":true}' \
				| "${EPREFIX}"/usr/libexec/${PN}/tune-helper >/dev/null 2>&1 \
				|| ewarn "Misc restore failed; some settings may stay changed until reboot"
		fi
	fi
}

pkg_postinst() {
	xdg_pkg_postinst
	udev_reload

	if [[ -e ${EROOT}/etc/polkit-1/rules.d/49-centurion.rules ]]; then
		ewarn "${EROOT}/etc/polkit-1/rules.d/49-centurion.rules exists and overrides the packaged"
		ewarn "  ${EROOT}/usr/share/polkit-1/rules.d/49-centurion.rules. If it is a leftover from an"
		ewarn "  older install (it may still match the whole com.centurion.* namespace), remove it."
	fi
	if [[ -n $(find "${EROOT}"/$(get_libdir)/elogind/system-sleep -name '*centurion*' 2>/dev/null) ]]; then
		ewarn "Old Centurion sleep hooks found in ${EROOT}/$(get_libdir)/elogind/system-sleep;"
		ewarn "  they now live in ${EROOT}/usr/lib/elogind/system-sleep. Remove the old copies."
	fi

	elog "Nothing is enabled automatically; every boot service is opt-in:"
	elog "  centurion-boot-guard       pauses boot presets after a crash (recommended)"
	elog "  nvcurve-autoload           boot-time GPU curve (★ Default in the NVIDIA tab)"
	elog "  centurion-tune             Optimizations boot preset (⏻ Apply at boot)"
	elog "  centurion-intel-uv         Intel undervolt boot/resume profile"
	elog "  centurion-intel-uv-daemon  AC/battery switch, periodic re-apply, hwphint"
	use netguard && elog "  centurion-netguard         Health → Network (IP blacklist, Wine/.exe guard)"
	elog "  OpenRC:  rc-update add <name> default   (centurion-boot-guard / -tune / -intel-uv: boot)"
	elog "  systemd: systemctl enable <name>.service"
	elog "centurion-calibrate-boot is one-shot: scheduling it from Autotune adds it to the"
	elog "  next boot and it removes itself afterwards (no rc-update needed)."
	elog "Keyboard lighting goes through pkexec (no udev uaccess rule); a wheel/sudo admin at"
	elog "  the machine is not asked for a password."
	elog "Lutris hooks: /usr/bin/centurion-gamemode PRE / POST / RUN (Game launch sub-tab)."
	elog "centurion-health-collector starts in each desktop session (XDG autostart) to keep the"
	elog "  memory leak (HC23), power limit (HC10) and audio dropout (HC34) checks supplied;"
	elog "  disable it in the desktop's autostart settings."

	optfeature "sound effects on the keyboard without USE=screencast or with PulseAudio (parec)" media-libs/libpulse
	# Not in the Gentoo repository: used when installed from another overlay (e.g. ::guru).
	optfeature "extra AMD CPU sensors (overlays, e.g. ::guru)" sys-kernel/zenpower3 sys-kernel/zenergy
	optfeature "Scenes → refresh rate on wlroots compositors (::guru)" gui-apps/wlr-randr
	optfeature "Scenes → screen brightness without logind (::guru)" app-misc/brightnessctl
	optfeature "the active scene / power profile in games (::guru)" games-util/mangohud
}

pkg_postrm() {
	xdg_pkg_postrm
	udev_reload

	if [[ -z ${REPLACED_BY_VERSION} ]]; then
		elog "Removed. Left in place (delete by hand; centurion-purge, run before the removal, lets you choose):"
		elog "  /etc/centurion, /etc/nvcurve   presets, boot profiles, network guard rules, GPU curves"
		elog "  /var/lib/centurion             BIOS memory-timing backups (AodSetupRpl-*: keep these), calibration,"
		elog "                                 boot history, kernel logs of crashes, data used per program and day"
		elog "  /var/log/centurion             write log, network guard and connection logs"
		elog "  /var/cache/centurion           probed values"
		elog "  per user: ~/.config/centurion, ~/.config/ryzen-curve-optimizer, ~/.local/state/centurion,"
		elog "            ~/.local/share/centurion, ~/.cache/centurion (settings, Health, process and game history)"
	fi
}
