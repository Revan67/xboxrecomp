/* Windows flush adapter; no device model or synthetic success. */
#pragma once
#ifdef _WIN32
static inline NTSTATUS xbox_flush_file_checked(HANDLE file,PXBOX_IO_STATUS_BLOCK ios)
{
    if(!ios)return STATUS_INVALID_PARAMETER;
    NTSTATUS result=STATUS_SUCCESS;
    if(!FlushFileBuffers(file))
        result=GetLastError()==ERROR_INVALID_HANDLE?STATUS_INVALID_HANDLE:STATUS_UNSUCCESSFUL;
    ios->Status=result;ios->Information=0;return result;
}
#endif
