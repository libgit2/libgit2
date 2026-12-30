#!/bin/sh
export MallocStackLogging=1
export MallocScribble=1
export MallocLogFile=/dev/null

# Exclude known Apple Security framework leak in CryptKit::FEEKeyInfoProvider
# which occurs during SSL/TLS handshakes and is not in libgit2's control
#
# Exclude a known leak in the system iconv, which does not free the state of
# its "zone" mapper when a converter is closed

export CLAR_AT_EXIT="leaks -quiet -exclude=SSLHandshake -exclude=_citrus_mapper_zone_mapper_init \$PPID"
exec "$@"
