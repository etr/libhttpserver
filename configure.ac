#
#     This file is part of libhttpserver
#     Copyright (C) 2011-2021 Sebastiano Merlino
#
#     This library is free software; you can redistribute it and/or
#     modify it under the terms of the GNU Lesser General Public
#     License as published by the Free Software Foundation; either
#     version 2.1 of the License, or (at your option) any later version.
#
#     This library is distributed in the hope that it will be useful,
#     but WITHOUT ANY WARRANTY; without even the implied warranty of
#     MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
#     Lesser General Public License for more details.
#
#     You should have received a copy of the GNU Lesser General Public
#     License along with this library; if not, write to the Free Software
#     Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA

#                                               -*- Autoconf -*-
# Process this file with autoconf to produce a configure script.

AC_PREREQ(2.57)
m4_define([libhttpserver_MAJOR_VERSION],[3])dnl
m4_define([libhttpserver_MINOR_VERSION],[0])dnl
m4_define([libhttpserver_REVISION],[0])dnl
m4_define([libhttpserver_PKG_VERSION],[libhttpserver_MAJOR_VERSION.libhttpserver_MINOR_VERSION.libhttpserver_REVISION])dnl
m4_define([libhttpserver_LDF_VERSION],[libhttpserver_MAJOR_VERSION:libhttpserver_MINOR_VERSION:libhttpserver_REVISION])dnl
AC_INIT([libhttpserver], libhttpserver_PKG_VERSION, [electrictwister2000@gmail.com])
AM_INIT_AUTOMAKE([subdir-objects])
AC_CONFIG_HEADERS([config.h])
AC_CONFIG_MACRO_DIR([m4])
AC_CANONICAL_HOST

# TASK-088: sgcheck (exp-sgcheck) was removed upstream in Valgrind 3.20; the
# CI Valgrind (ubuntu-latest -> 3.22) no longer ships it, so it is disabled
# by default here rather than probed and skipped. helgrind + drd stay on
# (their default) so the Valgrind lane runs memcheck + both race detectors.
# AX_VALGRIND_DFLT calls must precede AX_VALGRIND_CHECK.
AX_VALGRIND_DFLT([sgcheck], [off])
AX_VALGRIND_CHECK

OLD_CXXFLAGS=$CXXFLAGS
LT_INIT
AC_PROG_CC
AC_PROG_CXX()
AC_PROG_LN_S
CXXFLAGS=$OLD_CXXFLAGS
AC_LANG([C++])
AC_SYS_LARGEFILE

# Minimal feature-set required
AX_CXX_COMPILE_STDCXX([20], [noext], [mandatory])

# The native TLS provider stays private to its convenience library.
AC_ARG_ENABLE([v3-tls],
    [AS_HELP_STRING([--enable-v3-tls], [enable native OpenSSL 3.5 LTS provider (default=no)])],
    [], [enable_v3_tls=no])
AS_CASE([$enable_v3_tls], [yes|no], [],
    [AC_MSG_ERROR([--enable-v3-tls accepts only yes or no])])
AC_ARG_VAR([V3_TLS_CFLAGS], [private native provider include flags])
AC_ARG_VAR([V3_TLS_LIBS], [private native provider link flags])
AS_IF([test "x$enable_v3_tls" = xyes], [
    # Explicit selections never fall back to another installation.
    AS_IF([test "${V3_TLS_CFLAGS+set}" != set && test "${V3_TLS_LIBS+set}" != set], [
        AC_PATH_TOOL([PKG_CONFIG], [pkg-config])
        AS_IF([test -z "$PKG_CONFIG" || ! $PKG_CONFIG --exists openssl],
            [AC_MSG_ERROR([native TLS requires OpenSSL 3.5 LTS; select V3_TLS_CFLAGS and V3_TLS_LIBS])])
        V3_TLS_CFLAGS=`$PKG_CONFIG --cflags openssl`
        V3_TLS_LIBS=`$PKG_CONFIG --libs openssl`
    ])
    AS_IF([test -z "$V3_TLS_LIBS"],
        [AC_MSG_ERROR([native TLS requires OpenSSL 3.5 LTS library flags])])
    # Search paths precede ambient paths without repeating library objects.
    V3_TLS_LDFLAGS=
    for v3_flag in $V3_TLS_LIBS; do
        AS_CASE([$v3_flag], [-L*|-Wl,*|-F*],
            [V3_TLS_LDFLAGS="$V3_TLS_LDFLAGS $v3_flag"])
    done
    v3_saved_CPPFLAGS=$CPPFLAGS
    v3_saved_LIBS=$LIBS
    v3_saved_LDFLAGS=$LDFLAGS
    CPPFLAGS="$V3_TLS_CFLAGS $CPPFLAGS"
    LIBS="$V3_TLS_LIBS $LIBS"
    LDFLAGS="$V3_TLS_LDFLAGS $LDFLAGS"
    AC_MSG_CHECKING([for stable OpenSSL 3.5.9 or later in the 3.5 LTS line])
    AC_COMPILE_IFELSE([AC_LANG_SOURCE([[
        #include <openssl/opensslv.h>
        #ifdef LIBRESSL_VERSION_NUMBER
        #error LibreSSL is not the native provider
        #endif
        #if OPENSSL_VERSION_MAJOR != 3 || OPENSSL_VERSION_MINOR != 5 || OPENSSL_VERSION_PATCH < 9
        #error wrong LTS line or patch floor
        #endif
        static_assert(sizeof(OPENSSL_VERSION_PRE_RELEASE) == 1, "prerelease unsupported");
        int main() { return 0; }
    ]])], [AC_MSG_RESULT([yes])],
        [AC_MSG_ERROR([native TLS requires stable OpenSSL 3.5.9 or later in the 3.5 LTS line])])
    AC_MSG_CHECKING([for the linkable third-party QUIC TLS callback API])
    AC_LINK_IFELSE([AC_LANG_SOURCE([[
        #include <openssl/ssl.h>
        #include <openssl/core_dispatch.h>
        OSSL_FUNC_SSL_QUIC_TLS_crypto_send_fn *send_cb = nullptr;
        OSSL_FUNC_SSL_QUIC_TLS_crypto_recv_rcd_fn *recv_cb = nullptr;
        OSSL_FUNC_SSL_QUIC_TLS_crypto_release_rcd_fn *release_cb = nullptr;
        OSSL_FUNC_SSL_QUIC_TLS_yield_secret_fn *secret_cb = nullptr;
        OSSL_FUNC_SSL_QUIC_TLS_got_transport_params_fn *params_cb = nullptr;
        OSSL_FUNC_SSL_QUIC_TLS_alert_fn *alert_cb = nullptr;
        int ids[] = { OSSL_FUNC_SSL_QUIC_TLS_CRYPTO_SEND,
            OSSL_FUNC_SSL_QUIC_TLS_CRYPTO_RECV_RCD,
            OSSL_FUNC_SSL_QUIC_TLS_CRYPTO_RELEASE_RCD,
            OSSL_FUNC_SSL_QUIC_TLS_YIELD_SECRET,
            OSSL_FUNC_SSL_QUIC_TLS_GOT_TRANSPORT_PARAMS,
            OSSL_FUNC_SSL_QUIC_TLS_ALERT };
        auto *volatile callbacks = &SSL_set_quic_tls_cbs;
        auto *volatile parameters = &SSL_set_quic_tls_transport_params;
        auto *volatile early = &SSL_set_quic_tls_early_data_enabled;
        int main() { return callbacks == nullptr || parameters == nullptr || early == nullptr || ids[0] == 0; }
    ]])], [AC_MSG_RESULT([yes])],
        [AC_MSG_ERROR([native TLS requires the linkable OpenSSL 3.5 QUIC TLS callback API])])
    AC_MSG_CHECKING([that selected native provider libraries match their headers])
    AC_RUN_IFELSE([AC_LANG_SOURCE([[
        #include <openssl/crypto.h>
        #include <openssl/opensslv.h>
        int main() { return OpenSSL_version_num() != OPENSSL_VERSION_NUMBER
            || OPENSSL_version_pre_release()[0] != 0; }
    ]])], [AC_MSG_RESULT([yes])],
        [AC_MSG_ERROR([native TLS provider runtime does not match selected headers])],
        [AC_MSG_RESULT([cross compiling; runtime smoke required on target])])
    CPPFLAGS=$v3_saved_CPPFLAGS
    LIBS=$v3_saved_LIBS
    LDFLAGS=$v3_saved_LDFLAGS
    AC_DEFINE([NATIVE_V3_TLS], [1], [Build the private native TLS provider])
], [
    V3_TLS_CFLAGS=
    V3_TLS_LIBS=
    V3_TLS_LDFLAGS=
])
AM_CONDITIONAL([NATIVE_V3_TLS], [test "x$enable_v3_tls" = xyes])
AC_SUBST([V3_TLS_CFLAGS])
AC_SUBST([V3_TLS_LIBS])
AC_SUBST([V3_TLS_LDFLAGS])
AC_SUBST([enable_v3_tls])

native_srcdir=$srcdir

AC_MSG_CHECKING([whether it is possible to compile in the same directory])
AC_ARG_ENABLE([same-directory-build],
    [AS_HELP_STRING([--enable-same-directory-build],
        [enable to compile in the same directory. This is heavily discouraged. (def=no)])],
    [samedirectory="$enableval"],
    [samedirectory=no])
AC_MSG_RESULT([$samedirectory])

if test x"$samedirectory" = x"no"; then
    if test "`cd $srcdir; /bin/pwd`" = "`/bin/pwd`"; then
        AC_MSG_ERROR("you must configure in a separate build directory")
    fi
fi

is_windows=yes;
NETWORK_LIBS=""
case "$host" in
    *-mingw*)
        NETWORK_HEADER="winsock2.h"
        ADDITIONAL_LIBS="-lpthread"
        NETWORK_LIBS="-lws2_32 -lmswsock -lbcrypt"
        native_srcdir=$(cd $srcdir; pwd -W)
        ;;
    *-msys*)
        AC_MSG_WARN([
Building from MSYS environment. Binaries will depend on msys-2.0.dll.
For native Windows binaries, use the MinGW64 shell instead.
])
        NETWORK_HEADER="winsock2.h"
        ADDITIONAL_LIBS="-lpthread"
        NETWORK_LIBS="-lws2_32 -lmswsock -lbcrypt"
        native_srcdir=$(cd $srcdir; pwd -W)
        ;;
    *-cygwin*)
        NETWORK_HEADER="arpa/inet.h"
        ADDITIONAL_LIBS="-lpthread"
        ;;
    *)
        NETWORK_HEADER="arpa/inet.h"
        ADDITIONAL_LIBS=""
        is_windows=no
        ;;
esac

# Static OpenSSL on POSIX platforms requires the dynamic-loader library at
# link time; Windows resolves its loader through the system runtime and
# provides no libdl.
AS_IF([test "x$is_windows" = xyes], [V3_TLS_DL_LIBS=""], [V3_TLS_DL_LIBS="-ldl"])
AC_SUBST([V3_TLS_DL_LIBS])

# Programs that link the raw static v3core archive bypass libtool's
# dependency propagation, and the global LDFLAGS carrying NETWORK_LIBS
# precede the objects on automake link lines, so the Windows network
# libraries must ride the program LDADD explicitly, after the archive.
# POSIX libc resolves socket symbols implicitly.
AS_IF([test "x$is_windows" = xyes], [V3_NETWORK_LIBS="$NETWORK_LIBS"], [V3_NETWORK_LIBS=""])
AC_SUBST([V3_NETWORK_LIBS])

# Checks for header files.
AC_CHECK_HEADER([stdint.h],[],[AC_MSG_ERROR("stdint.h not found")])
AC_CHECK_HEADER([inttypes.h],[],[AC_MSG_ERROR("inttypes.h not found")])
AC_CHECK_HEADER([errno.h],[],[AC_MSG_ERROR("errno.h not found")])
AC_CHECK_HEADER([unistd.h],[],[AC_MSG_ERROR("unistd.h not found")])
AC_CHECK_HEADER([ctype.h],[],[AC_MSG_ERROR("cctype not found")])
AC_CHECK_HEADER([sys/stat.h],[],[AC_MSG_ERROR("sys/stat.h not found")])
AC_CHECK_HEADER([sys/types.h],[],[AC_MSG_ERROR("sys/types.h not found")])
AC_CHECK_HEADER([$NETWORK_HEADER],[],[AC_MSG_ERROR("$NETWORK_HEADER not found")])
AC_CHECK_HEADER([signal.h],[],[AC_MSG_ERROR("signal.h not found")])


# TASK-068: portable secure-zero primitive selection. Probe for
# explicit_bzero (glibc / musl / FreeBSD / OpenBSD / *BSD). The header
# httpserver/detail/secure_zero.hpp dispatches at compile time based on
# whether this is available. Windows takes the RtlSecureZeroMemory
# branch; macOS and other platforms without explicit_bzero take the
# portable volatile + asm-clobber fallback (which has the same security
# guarantee without the __STDC_WANT_LIB_EXT1__ include-order coupling
# that memset_s would impose on a transitively-included header).
#
# The HAVE_EXPLICIT_BZERO macro is pushed into AM_CXXFLAGS / AM_CFLAGS
# so it reaches the header without requiring an
# explicit `#include "config.h"` from secure_zero.hpp.
AC_CHECK_DECLS([explicit_bzero], [], [], [[#include <string.h>]])
AS_IF([test "x$ac_cv_have_decl_explicit_bzero" = "xyes"],
    [AM_CXXFLAGS="$AM_CXXFLAGS -DHAVE_EXPLICIT_BZERO"
     AM_CFLAGS="$AM_CFLAGS -DHAVE_EXPLICIT_BZERO"])

CXXFLAGS="-D_REENTRANT $CXXFLAGS"
# Libtool-only flags belong in the library target, never compiler LDFLAGS.
LDFLAGS="$NETWORK_LIBS $ADDITIONAL_LIBS $LDFLAGS"
AM_CONDITIONAL([COND_CROSS_COMPILE], [test "x$cross_compiling" = xyes])
# Static consumers need the same socket and thread libraries as the aggregate.
LHT_LIBDEPS="-lpthread $NETWORK_LIBS"
AC_SUBST([LHT_LIBDEPS])

AC_MSG_CHECKING([whether to build with TCP_FASTOPEN support])
AC_ARG_ENABLE([fastopen],
    [AS_HELP_STRING([--enable-fastopen],
        [enable use of TCP_FASTOPEN (def=yes)])],
    [fastopen="$enableval"],
    [fastopen=yes])
AC_MSG_RESULT([$fastopen])

is_fastopen_supported=no;
if test x"$fastopen" = x"yes" && test x"$is_windows" = x"no"; then
    major=`uname -r | cut -d. -f1`
    minor=`uname -r | cut -d. -f2`
    if test "$major" -ge 4 || { test "$major" -eq 3 && test "$minor" -ge 7; }; then
        CXXFLAGS="-DUSE_FASTOPEN $CXXFLAGS";
        is_fastopen_supported=yes;
    fi
fi

AC_MSG_CHECKING([whether to link statically])
AC_ARG_ENABLE([static],
    [AS_HELP_STRING([--enable-static],
        [enable use static linking (def=yes)])],
    [static="$enableval"],
    [static=yes])
AC_MSG_RESULT([$static])

if test x"$static" = x"$yes"; then
    LDFLAGS="-static $LDFLAGS";
fi

m4_pattern_allow([AC_TYPE_SIZE_T])
m4_pattern_allow([AC_TYPE_UINT16_T])
m4_pattern_allow([AC_TYPE_UINT32_T])
m4_pattern_allow([AC_TYPE_UINT64_T])

# Checks for typedefs, structures, and compiler characteristics.
AC_TYPE_SIZE_T
AC_TYPE_UINT16_T
AC_TYPE_UINT32_T
AC_TYPE_UINT64_T


AC_MSG_CHECKING([whether to build with debug information])
AC_ARG_ENABLE([debug],
    [AS_HELP_STRING([--enable-debug],
        [enable debug data generation (def=no)])],
    [debugit="$enableval"],
    [debugit=no])
AC_MSG_RESULT([$debugit])

AM_LDFLAGS="-lstdc++"

if test x"$debugit" = x"yes"; then
    AC_DEFINE([DEBUG],[],[Debug Mode])
    # -std=c++20 is injected by AX_CXX_COMPILE_STDCXX into the CXX variable,
    # not repeated here.  Omitting it avoids a double-standard flag conflict.
    AM_CXXFLAGS="$AM_CXXFLAGS -DDEBUG -g -Wall -Wextra -Werror -pedantic -Wno-unused-command-line-argument -O0"
    AM_CFLAGS="$AM_CXXFLAGS -DDEBUG -g -Wall -Wextra -Werror -pedantic -Wno-unused-command-line-argument -O0"
else
    AC_DEFINE([NDEBUG],[],[No-debug Mode])
    AM_CXXFLAGS="$AM_CXXFLAGS -O3"
    AM_CFLAGS="$AM_CXXFLAGS -O3"
fi

# Linux/libstdc++ race tests interpose the publication/notification boundary.
# These flags apply only to task_race, never the library or public headers.
TASK_RACE_WRAP_CPPFLAGS=""
TASK_RACE_WRAP_LDFLAGS=""
case $host_os in
    linux* )
        AC_COMPILE_IFELSE([AC_LANG_SOURCE([[
            #include <condition_variable>
            #ifndef __GLIBCXX__
            #error libstdc++ interposition unavailable
            #endif
            int main() { return 0; }
        ]])], [
            TASK_RACE_WRAP_CPPFLAGS="-DLHS_TEST_POST_TAIL_WRAP"
            TASK_RACE_WRAP_LDFLAGS="-Wl,--wrap=pthread_mutex_unlock -Wl,--wrap=_ZNSt18condition_variable10notify_oneEv"
        ])
        ;;
esac
AC_SUBST([TASK_RACE_WRAP_CPPFLAGS])
AC_SUBST([TASK_RACE_WRAP_LDFLAGS])

# Force body publication between owner observations in the native H3 test only.
H3_STREAM_RACE_CPPFLAGS=""
H3_STREAM_RACE_LDFLAGS=""
case $host_os in
    linux* | freebsd* )
        H3_STREAM_RACE_CPPFLAGS="-DLHS_TEST_H3_STREAM_RACE"
        H3_STREAM_RACE_LDFLAGS="-Wl,--wrap=pthread_mutex_unlock"
        ;;
esac
AC_SUBST([H3_STREAM_RACE_CPPFLAGS])
AC_SUBST([H3_STREAM_RACE_LDFLAGS])

# Preserve allocation-failure coverage without replacing sanitizer-owned new.
EXTERNAL_READINESS_WRAP_CPPFLAGS=""
EXTERNAL_READINESS_WRAP_LDFLAGS=""
case $host_os in
    linux* | freebsd* )
        EXTERNAL_READINESS_WRAP_CPPFLAGS="-DLHS_TEST_WRAP_OPERATOR_NEW"
        EXTERNAL_READINESS_WRAP_LDFLAGS="-Wl,--wrap=_Znwm -Wl,--wrap=_Znwj"
        ;;
esac
AC_SUBST([EXTERNAL_READINESS_WRAP_CPPFLAGS])
AC_SUBST([EXTERNAL_READINESS_WRAP_LDFLAGS])

# The QUIC interop endpoint binary is packaged into the pinned network-simulator
# endpoint container (test packaging only), whose base image ships OpenSSL 3.0
# while the private provider is OpenSSL 3.5. The image build copies the provider
# shared libraries to /providerlib; this runpath makes the packaged binary
# resolve them there before the container's system directories. Only ELF hosts
# take the flag; the lane itself runs on Linux CI.
QUIC_INTEROP_ENDPOINT_LDFLAGS=""
case $host_os in
    linux* )
        QUIC_INTEROP_ENDPOINT_LDFLAGS="-Wl,-rpath,/providerlib"
        ;;
esac
AC_SUBST([QUIC_INTEROP_ENDPOINT_LDFLAGS])

case $host_os in
    darwin* )
        AM_CXXFLAGS="$AM_CXXFLAGS -DDARWIN"
        AM_CFLAGS="$AM_CFLAGS -DDARWIN"
        ;;
    freebsd* )
        AM_LDFLAGS=""
        ;;
esac

AC_MSG_CHECKING([whether to build with coverage information])
AC_ARG_ENABLE([coverage],
    [AS_HELP_STRING([--enable-coverage],
        [enable coverage data generation (def=no)])],
    [coverit="$enableval"],
    [coverit=no])
AC_MSG_RESULT([$coverit])

if test x"$coverit" = x"yes"; then
    case $host_os in
        darwin* )
            echo "Coverage not supported on OSX"
            cond_gcov="no"
            ;;
        *)
            AC_CHECK_PROG(GCOV, gcov, gcov)
            cond_gcov="yes"
            ;;
    esac
fi

AC_ARG_ENABLE([[examples]],
  [AS_HELP_STRING([[--disable-examples]], [do not build any examples])], ,
    [enable_examples=yes])
test "x$enable_examples" = "xno" || enable_examples=yes
AM_CONDITIONAL([BUILD_EXAMPLES], [test "x$enable_examples" = "xyes"])

AM_CONDITIONAL([COND_GCOV],[test x"$cond_gcov" = x"yes"])
AC_SUBST(COND_GCOV)

DX_HTML_FEATURE(ON)
DX_CHM_FEATURE(OFF)
DX_CHI_FEATURE(OFF)
DX_MAN_FEATURE(ON)
DX_RTF_FEATURE(OFF)
DX_XML_FEATURE(OFF)
DX_PDF_FEATURE(OFF)
DX_PS_FEATURE(OFF)
DX_INIT_DOXYGEN([$PACKAGE_NAME],[doxyconfig.in])

# Export the libtool version-number triple so src/Makefile.am can scope it
# to libhttpserver_la_LDFLAGS rather than injecting it into the global LDFLAGS
# (which would affect all link steps, not just the shared library).
LHT_LDF_VERSION="libhttpserver_LDF_VERSION"
AC_SUBST(LHT_LDF_VERSION)

AC_SUBST(LHT_LIBDEPS)
AC_SUBST(AM_CXXFLAGS)
AC_SUBST(AM_CFLAGS)
AC_SUBST(AM_LDFLAGS)
AC_SUBST(CPPFLAGS)
AC_SUBST(LIBS)
AC_SUBST(LDFLAGS)
AC_SUBST(EXT_LIB_PATH)
AC_SUBST(EXT_LIBS)

AC_CONFIG_FILES([test/test_content:test/test_content])
AC_CONFIG_FILES([test/test_content_2:test/test_content_2])
AC_CONFIG_FILES([test/test_content_empty:test/test_content_empty])
AC_CONFIG_FILES([test/test_content_large:test/test_content_large])
AC_CONFIG_FILES([test/cert.pem:test/cert.pem])
AC_CONFIG_FILES([test/key.pem:test/key.pem])
AC_CONFIG_FILES([test/test_root_ca.pem:test/test_root_ca.pem])
AC_CONFIG_FILES([test/client_cert.pem:test/client_cert.pem])
AC_CONFIG_FILES([test/client_key.pem:test/client_key.pem])
AC_CONFIG_FILES([test/client_cert_no_cn.pem:test/client_cert_no_cn.pem])
AC_CONFIG_FILES([test/client_key_no_cn.pem:test/client_key_no_cn.pem])
AC_CONFIG_FILES([test/client_cert_untrusted.pem:test/client_cert_untrusted.pem])
AC_CONFIG_FILES([test/client_key_untrusted.pem:test/client_key_untrusted.pem])
AC_CONFIG_FILES([test/libhttpserver.supp:test/libhttpserver.supp])
# TASK-088: helgrind/drd suppression files must be copied into the build dir
# so VALGRIND_SUPPRESSIONS_FILES (bare filenames, resolved against builddir)
# find them in an out-of-tree build — mirroring libhttpserver.supp above.
AC_CONFIG_FILES([test/valgrind-helgrind.supp:test/valgrind-helgrind.supp])
AC_CONFIG_FILES([test/valgrind-drd.supp:test/valgrind-drd.supp])

AC_OUTPUT(
      libhttpserver.pc
      Makefile
      doc/Makefile
      src/Makefile
      test/Makefile
      examples/Makefile
)

AC_MSG_NOTICE([Configuration Summary:
  Operating System:  ${host_os}
  Host triplet    :  ${host}
  Target directory:  ${prefix}
  License         :  LGPL only
  Debug	          :  ${debugit}
  Native provider :  ${enable_v3_tls}
  TCP_FASTOPEN    :  ${is_fastopen_supported}
  Static          :  ${static}
  Windows build   :  ${is_windows}
  Build examples  :  ${enable_examples}
])
