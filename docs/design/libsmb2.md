# Replace libsmbclient with libsmb2

**Status:** Proposed\
**Author:** @sundermann\
**Affected areas:** Filesystem, networking, settings, depends\
**Related PRs:** None yet\
**Forum thread:** None yet

## Summary

I propose replacing Samba's `libsmbclient` with `libsmb2` on POSIX platforms.
Building Samba has long been problematic due to its complex Waf build system,
lack of native support for static linking and considerable build overhead.
`libsmb2` provides a much smaller alternative with an asynchronous API and
has already demonstrated performance improvements in our initial benchmarks.
We already use `libnfs`, a similar library by the same author.
The main question is whether we are comfortable dropping support for SMBv1,
which has long been deprecated and is considered insecure.

## Why

Kodi maintains a considerable number of Samba patches to support
cross-compilation, static linking and individual platforms. We also build
additional host tools exclusively for Samba.

The current implementation carries additional complexity to accommodate
Samba's global state, threading requirements and configuration handling.

[libsmb2](https://github.com/sahlberg/libsmb2) is a dedicated SMB2 and SMB3
client library that would simplify both our build infrastructure and SMB
implementation.

## What it touches

- POSIX SMB filesystem implementation
- SMB connection management
- SMB client settings and advanced settings
- Build dependencies and packaging

The native Windows SMB implementation remains unchanged.

## What breaks

Kodi would keep the `smb://` URL format, stored credentials and workgroup
setting. Some existing sources would still need changes.

- **SMBv1-only servers.** Kodi already defaults to SMBv2.1 as the minimum
  protocol. Users would lose the option to enable SMBv1. They would need to
  enable SMBv2 or SMBv3 on the server or use another file-sharing protocol.
- **DFS namespaces.** The bundled client would not follow DFS referrals.
  Users would need to point their sources directly at the target shares.
- **Server names.** Kodi would lose Samba's NetBIOS broadcast and WINS
  lookups. Even on SMBv2 or SMBv3, a source such as `smb://NAS/media/`
  would stop working if only Samba could resolve `NAS`. Users could replace
  `NAS` with a resolvable hostname or the server's IP address.

The following Samba-specific functionality would also be removed:

- WINS server configuration
- Legacy SMBv1 authentication settings
- DOS code page overrides
- Custom `smb.conf` configuration

The bundled client would not support Kerberos authentication.

## Open questions

1. Are we comfortable dropping SMBv1 support entirely?
2. Are DFS referrals, Kerberos authentication or other Samba-specific features
   sufficiently important to prevent this migration?
3. Should we support libsmb2 6.x to accommodate existing distribution packages,
   or require version 7?
4. Are there particular NAS devices or server implementations that should be
   tested before proceeding?

## Proposal

Replace libsmbclient with libsmb2 across all supported POSIX platforms.

Retain Kodi's existing synchronous filesystem interface while using the
asynchronous libsmb2 API internally. Preserve connection pooling, concurrent
filesystem operations and connection recovery.

Use pipelined reads to allow multiple outstanding requests on a single
connection, potentially improving throughput on higher-latency networks.

Keep WS-Discovery and Zeroconf for server discovery.

Build libsmb2 7.0.0 through our regular depends infrastructure and provide
the existing CMake internal dependency mechanism for other builds.

Support external libsmb2 versions starting at 6.1.0. Older versions lack
access to DOS file attributes, which limits hidden and read-only file
detection.

## Options and trade-offs

### Keep libsmbclient

Preserves existing compatibility at the cost of maintaining the current build
infrastructure and Samba-specific workarounds.

### Support both implementations

Allows users to retain SMBv1 and other Samba-specific functionality. This
would require maintaining and testing two implementations of the same
filesystem backend and would retain much of the existing dependency burden.

### Replace libsmbclient with libsmb2

Simplifies the implementation and build infrastructure while sacrificing
compatibility with SMBv1 and some Samba-specific functionality.

This is the preferred option.

## Could it be isolated?

An SMB VFS add-on would be possible in principle. However, SMB is a widely
used filesystem in Kodi, and moving it into an add-on would introduce
additional packaging, deployment and availability considerations.

The replacement can already be largely isolated within the existing POSIX
SMB implementation without changing Kodi's filesystem interfaces.

## Merge plan

1. Remove SMBv1 and obsolete Samba-specific settings.
2. Replace the POSIX SMB implementation and build dependencies.
3. Introduce pipelined reads.
4. Update platform build documentation and document compatibility limitations.

The implementation would undergo normal technical review following agreement
on the design.

## Proof of concept

A working [proof-of-concept branch](https://github.com/sundermann/xbmc/tree/t3/replace-libsmbclient-with-libsamba)
is available.

The implementation currently changes 49 files, adding 1,079 lines and
removing 3,966 lines.

Initial side-by-side benchmarks against a local Samba server yielded the
following results. Timings are the median of three runs per implementation.

| Workload | libsmbclient | libsmb2 | Time reduction |
|---|---:|---:|---:|
| Concurrent directory listings, stat calls and reads | 476 ms | 254 ms | 47% |
| Writing, listing, checking metadata and reading back files | 287 ms | 225 ms | 22% |

These results are encouraging, although sustained playback throughput and
performance on higher-latency networks still need to be measured.

The implementation has been tested with libsmb2 6.1, 6.2 and 7.0.0,
including concurrent access, connection recovery, guest access, signing and
encrypted shares.

The dependency has also been built for Linux, macOS, iOS, tvOS and webOS.

Further testing against Windows servers, NAS appliances and real-world
playback workloads would be valuable.

## History

- 2026-12-23 — Initial proposal.
