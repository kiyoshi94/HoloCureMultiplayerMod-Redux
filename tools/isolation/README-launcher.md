# Restricted test launcher

`restricted_launcher.cpp` is a Windows-only, test-only launcher. It is separate from
the gameplay DLL and is not an installer or a production security sandbox.

## Build

Use the installed VS 2022 x64 Native Tools command prompt, from the repository root:

```bat
mkdir local\isolation-build
cd local\isolation-build
cl /nologo /std:c++17 /EHsc /W4 /WX /MT /DUNICODE /D_UNICODE /Fe:restricted_launcher.exe /Fo:restricted_launcher.obj ..\..\tools\isolation\restricted_launcher.cpp
```

The executable location matters: the fixture and game commands derive the private
`local` directory from `local/isolation-build/restricted_launcher.exe`.
No extra library download is needed. All build results remain ignored under `local`.

## Token and process lifetime

The final token is **fully restricted**, with maximum privileges disabled. Its
restricting SID list contains a fresh random SID, Everyone, the exact source logon
SID, and BUILTIN Users. Users permits Windows DLL read/execute access. The fresh SID
is added to the new token's default DACL so the child can initialize and use its own
new kernel objects. The source token and existing kernel-object DACLs are unchanged.

The launcher grants its random SID inherited access on the designated private test
fixture/instance root only. It never changes original install/save ACLs. Fixture
runs save the original root DACL in their ignored evidence directory before adding
the SID. Grants are deliberately retained on private fixtures for inspection; they
are not applied to original paths. Each SID is unique to its run.

Children receive a minimal private environment: `COOP_TEST_ROOT`,
`USERPROFILE=<root>/profile`, `LOCALAPPDATA=<root>/profile/AppData/Local`,
`APPDATA=<root>/profile/AppData/Roaming`, and `TEMP`/`TMP=<root>/profile/Temp`.
Steam/account/developer environment variables are not forwarded.

Normal test runs use a newly created private desktop on the existing window station.
The launcher supplies an ACL when creating that new desktop; it never edits the
default desktop or window-station ACL. It never switches the visible desktop.
Children are created suspended, with no inherited handles and no console window,
then assigned to an unnamed kill-on-close job before being resumed. Startup requests
minimized/no activation. Cleanup uses owned process/job handles rather than process
names. The job is not inheritable; descendants remain in it.

## Safe probes

All arguments below are absolute paths. These commands launch only probe/helper
processes, not HoloCure:

```text
restricted_launcher.exe --self-test <repository>/local
restricted_launcher.exe --check-protected-paths <repository>/local
restricted_launcher.exe --fixture <repository>/local/isolation/loader-fixture-v3 0
restricted_launcher.exe --fixture-unrestricted-control <repository>/local/isolation/loader-fixture-v3 94
```

`--self-test` creates a fresh ignored allowed/denied fixture. The parent proves the
denied fixture is ordinarily writable by the same Windows user. A real restricted
child must create, modify, rename, delete and use inherited permissions inside the
allowed root; external create/write/append/delete/rename/directory/metadata/DACL/owner
requests must fail with `ERROR_ACCESS_DENIED`. The parent checks the denied sentinel
is unchanged. A separate test closes a job and proves that both its child and
grandchild exit while a same-executable decoy outside that job survives. The parent
then cleans up only that exact owned decoy handle. Probes have 15-second deadlines;
readiness waits are 10 seconds and process cleanup waits are 5 seconds.

`--check-protected-paths` reads the private `local/protected-paths.txt`. Its UTF-8
lines have the form `D|<absolute-directory>` or `F|<absolute-file>`. Parent metadata
checks establish that each original exists and has the expected type. The restricted
child then requests existing handles with mutation-related rights and immediately
closes every handle. It never writes contents, calls deletion, or modifies ACLs on
these originals. Directory requests cover add-file, add-subdirectory, delete-child,
delete, DACL, owner and attributes; file requests cover write, append, delete, DACL,
owner and attributes. Every request must fail specifically with access denied.
The same-token probe is repeated immediately before a permitted game launch.

`--fixture` accepts only `loader_fixture.exe` beneath repository `local/isolation`.
It checks the expected exit, current owned PID in readiness, and fixture output.
Expected rejection controls must produce no `fixture-result.json`. Previous markers
are archived in a new ignored evidence directory so stale files cannot pass a run.
It does not accept arbitrary executable paths.

`--self-test-existing-desktop` exists for fixture diagnostics only and provides no
private UI boundary. Game mode always requires creation of the private desktop.

## Optional debugger mode

```text
restricted_launcher.exe --debug-self-test <repository>/local
restricted_launcher.exe --game-debug <repository>/local/instances/host
```

`--game-debug` preserves every ordinary `--game` preflight, the restricted token,
private desktop, owned job, and bounded lifetime (90 seconds by default, at most 300).
It additionally starts the
owned process with `DEBUG_ONLY_THIS_PROCESS`. The same creating thread services
Windows debug events, continues the initial loader breakpoint, and passes other
first-chance exceptions through normal exception dispatch. Descendants remain in
the owned job but are not debugged.

On a second-chance exception, the launcher records exception code/address,
thread/PID, parameters, x64 registers and the matching loaded image's full path,
base and relative offset. Module sizes come from loaded PE headers and paths from
debug-event image handles. Unknown module/context data is labelled unknown or
recorded with its Windows error. It writes unique `debug-crash-<pid>-<tick>.txt`
and `.dmp` files under the ignored private instance root. DbgHelp's
`MiniDumpWriteDump` runs in the launcher, with exception/context pointers in the
launcher's address space. No symbols are initialized or downloaded. The dump uses
normal minidump data plus thread information, not a full process-memory dump.

Recording does not swallow the crash: the exception is continued as unhandled,
and ordinary clean-exit requirements still fail on its original crash code. The
debug loop continues processing exit events when its owned job is closed at the
deadline. The debugger's own exit also retains Windows' default debuggee kill
behavior. Dump files and paths can contain private state and remain ignored.

`--debug-self-test` launches only three synthetic restricted helpers: normal exit,
a deliberate unhandled access violation, and a sleeping process that exceeds a
one-second test deadline. All three checks passed on 2026-11-10: initial breakpoint
handling preserved exit zero; the access violation produced second-chance
`0xC0000005`, the helper module path/base/offset and a successful minidump; the
deadline terminated the owned sleeper. No HoloCure launch was used to validate this
debugger. Pre-debug source, README and executable were backed up under ignored
`local/isolation-build/debug-backup-v1`.

Known compatibility limit: an actual GameMaker/Aurie debug startup subsequently
reported a second-chance `EXCEPTION_BREAKPOINT` in ntdll before guard readiness.
The helper tests do not establish game compatibility. This optional diagnostic mode
does not swallow extra breakpoints to force startup; ordinary `--game` remains the
mode for LAN testing.

## Private game smoke mode

```text
restricted_launcher.exe --game <repository>/local/instances/host
restricted_launcher.exe --game <repository>/local/instances/guest
restricted_launcher.exe --game <repository>/local/instances/host 300
restricted_launcher.exe --preflight-only <repository>/local/instances/host
```

Only these exact private roots are accepted. The marker, guard, offline Steam DLL,
and test multiplayer DLL must already exist; stale readiness/probe markers cause
rejection. Marker text accepts no newline, LF, or CRLF. Junction/symlink traversal is
rejected. Before modifying the private fixture or starting any child, launch
preflight requires at least 2 GiB available physical RAM and inspects the full image
path of every existing `HoloCure.exe`. An unrelated/original image, an unverifiable
image, or an already-running copy of the selected instance blocks launch; a running
copy of the other exact private host/guest instance is allowed. It does not kill
existing processes. These are point-in-time checks, not a global cross-process lock.
`--preflight-only` performs those read-only checks without launching any child.
The protected-path probe must pass using the **same token** that will run
the game. The launcher prints and flushes the owned game PID, allowing the separate
bridge driver to test it and request quit. An optional integer lifetime from 1 through
300 seconds supports two concurrent LAN test copies, with the existing 90-second
default retained. Timeout closes only that launcher's owned job. Successful completion requires exit code zero and
matching current-PID guard and bridge readiness files. Original hashes must still
be checked independently by the caller before/after any smoke test.

## Actual probe evidence, 2026-11-10

- VS 2022 v143 `/W4 /WX /MT` compilation passed.
- Random-only startup failed with `0xC0000142`; creating a private window station
  failed with Windows error 5. A new desktop on the current station works when host
  process restrictions permit it. No default UI ACL was changed.
- Adding a random SID to the new token's default DACL resolved child startup.
- A `WRITE_RESTRICTED` token passed the disposable IO probe but **failed** the real
  protected-path check: it granted `FILE_DELETE_CHILD` on the original save folder.
  No delete was attempted. This was rejected as insufficient protection.
- The final fully restricted token passed the full IO and job/decoy tests.
- All 23 protected original paths passed 140 existing-handle access-denial checks.
- The patched v3 loader helper exited zero under the final token and reported native
  folder redirection, guard-before-main, offline extension loading, and offline stub
  path/version checks true.
- Unrestricted-token, missing-marker, and missing-stub helper controls each exited
  94 before fixture output. These are helper tests, not gameplay validation.
- The bounded-lifetime extension compiled with `/W4 /WX`. Read-only launch preflight
  passed with more than 5 GiB available. A disposable copy of the launcher named
  `HoloCure.exe`, running only its sleeping synthetic helper, was correctly refused
  as an unrelated image; its exact owned process was then terminated. Lifetime
  values `0`, `301` and `90junk` were rejected before launch. Evidence is under
  ignored `local/launcher-preflight-synthetic-v1`; pre-change files were backed up
  under `local/isolation-build/lan-lifetime-backup-v1`.

Private evidence remains under ignored `local/isolation-*`, `local/protected-probe-*`
and `local/fixture-run-*`. No HoloCure launch was performed by the launcher author
while establishing these checks; any later game results must be recorded separately.

## Limits

Objects granting write access to Everyone, the logon SID, or BUILTIN Users can still
be writable. This is why the actual protected-original check is mandatory and why
this is not a universal filesystem boundary. Access denial does not attest to every
possible save path or future ACL change. File hashes remain an independent check.

Restricted tokens do not disable networking. The token retains the Windows user's
identity; named pipes, COM/RPC brokers, Steam IPC or other services may authorize
that identity differently. The private desktop does not prove IPC isolation. The
separate offline Steam stub/native guard and their validation remain required.
This launcher cannot promise isolation from every account or service, nor validate
two-player HoloCure behavior by itself.

Primary references:

- [CreateRestrictedToken](https://learn.microsoft.com/en-us/windows/win32/api/securitybaseapi/nf-securitybaseapi-createrestrictedtoken)
- [Restricted tokens](https://learn.microsoft.com/en-us/windows/win32/secauthz/restricted-tokens)
- [CreateProcessAsUserW](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-createprocessasuserw)
- [Desktop security](https://learn.microsoft.com/en-us/windows/win32/winstation/desktop-security-and-access-rights)
- [Debugger exception handling](https://learn.microsoft.com/en-us/windows/win32/debug/debugger-exception-handling)
- [MiniDumpWriteDump](https://learn.microsoft.com/en-us/windows/win32/api/minidumpapiset/nf-minidumpapiset-minidumpwritedump)
- [Minidump exception pointers](https://learn.microsoft.com/en-us/windows/win32/api/minidumpapiset/ns-minidumpapiset-minidump_exception_information)
