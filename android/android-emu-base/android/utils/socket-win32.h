// Copyright 2026 jinghero
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <winsock2.h>
#include <windows.h>

// Keep socket()'s overlapped I/O, but never give child processes a copy.
static inline SOCKET socket_win32_create(int domain, int type, int protocol)
{
    return WSASocketW(domain, type, protocol, NULL, 0,
                      WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
}

// accept() has no flags argument. Clear inheritance before publishing the
// socket, including when the listener was supplied by another component.
static inline SOCKET socket_win32_accept(SOCKET listener, struct sockaddr *addr,
                                         int *len)
{
    SOCKET client = accept(listener, addr, len);
    if (client != INVALID_SOCKET &&
        !SetHandleInformation((HANDLE)client, HANDLE_FLAG_INHERIT, 0)) {
        DWORD error = GetLastError();
        closesocket(client);
        WSASetLastError(error);
        return INVALID_SOCKET;
    }
    return client;
}
