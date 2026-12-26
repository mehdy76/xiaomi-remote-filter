#pragma once
#define WIN32_NO_STATUS // ntstatus.h, from wdf.h, defines them all
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <wdf.h>
#include <hidport.h>
#include <TraceLoggingProvider.h>

TRACELOGGING_DECLARE_PROVIDER(g_trace);

#define AUDIO_SIZE 20 // bytes of a packet: 40 samples, IMA ADPCM, 16 kHz

typedef struct {
    UCHAR length;
    BYTE data[63]; // the first byte is the report id
} REPORT;

typedef struct {
    REPORT *reports;
    ULONG size, first, count;
} FIFO;

typedef struct {
    HANDLE thread, stop, wake;
    volatile LONG packets;   // received since the driver started
    volatile LONG reconnect; // the subscriptions may be lost
    WCHAR parent[256];
} MICROPHONE;

typedef struct {
    WDFQUEUE reads; // reads of hidclass, waiting for a report
    WDFREQUEST lowerRead;
    WDFMEMORY lowerMemory;
    WDFREQUEST stopRequest;
    WDFMEMORY stopReport, stopId;

    SRWLOCK lock; // of all that follows
    BOOLEAN reading, cancelling; // lowerRead
    BOOLEAN delivering;
    BOOLEAN stopping; // stopRequest
    BOOLEAN buttonDown, listening;
    BYTE sequence;
    FIFO buttons, audio;
    REPORT buttonReports[16], audioReports[128];

    MICROPHONE microphone;
} FILTER;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(FILTER, GetFilter)

void PushAudio(WDFDEVICE device, const BYTE *data, ULONG length);
void MicrophoneInit(WDFDEVICE device);
void MicrophoneWake(WDFDEVICE device, BOOLEAN reconnect);
void MicrophoneCleanup(WDFDEVICE device);
