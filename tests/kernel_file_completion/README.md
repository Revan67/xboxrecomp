# Event-based read completion (Windows)

This harness calls the real guest kernel thunk bridge with a synthetic file,
guest handle tokens, a synchronization event, and a guest IO_STATUS_BLOCK.
No title dump or generated game code is required.

```powershell
cmake -S tests/kernel_file_completion -B build/kernel-file-completion -A x64
cmake --build build/kernel-file-completion --config Release
ctest --test-dir build/kernel-file-completion -C Release --output-on-failure
```

Checks asynchronous opens through NtCreateFile and NtOpenFile, duplicated
handle mode, final status and byte count, positioned and short reads, EOF,
eventless reads, both synchronous open modes, stack cleanup, and one consumable
event signal. The fixture and the sparse disk images created by path setup
are removed at the end.

The host backend still reads synchronously. Successful event-based reads on
guest asynchronous handles expose STATUS_PENDING while publishing the final
IOSB and bytes before signaling the event. This matches the observed original
DVD stream path and avoids selecting both the title's inline and worker
completion paths. This test does not establish a general asynchronous-I/O or
APC scheduler; APC delivery, error returns, and eventless reads retain their
existing behavior.
