// Receives the packets of the microphone.
// The remote sends them as notifications of characteristics that it does not declare as
// notifiable, so HidOverGatt never subscribes to them, and Windows keeps the HID service
// to itself. This goes through the interface that HidOverGatt itself uses, which is NOT
// DOCUMENTED: an update of Windows may change it. Everything here may fail without
// consequence for the buttons.
#include "filter.h"
#include <roapi.h>
#include <winstring.h>
#include <initguid.h>
#include <devpkey.h>

EXTERN_C IMAGE_DOS_HEADER __ImageBase;

static const WCHAR g_className[] = L"Microsoft.Bluetooth.Profiles.Gatt.Interface.GattClientDevice";
static const GUID IID_DeviceFactory = { 0xCBAA1A5F, 0xDCEF, 0x508B, { 0xac, 0xc6, 0x15, 0x8f, 0x1e, 0x16, 0x0c, 0x0f } };
static const GUID IID_Device = { 0x6BBEDE1F, 0x797F, 0x5C17, { 0x8a, 0xc7, 0x3f, 0x34, 0x20, 0x37, 0xcb, 0x59 } };
static const GUID IID_Session = { 0x2649EC18, 0x224F, 0x50B0, { 0xb9, 0xa9, 0xb4, 0xcf, 0x64, 0x40, 0x24, 0x7a } };
static const GUID IID_Characteristic = { 0x545F0F64, 0x43C1, 0x545E, { 0xb6, 0x1d, 0xb3, 0x7a, 0xcb, 0xfb, 0x7e, 0x1a } };
static const GUID IID_ValueHandler = { 0x66CB47B3, 0xF9EB, 0x5F67, { 0xb7, 0xa1, 0xda, 0x7a, 0x96, 0xb7, 0xab, 0x56 } };
static const GUID IID_BufferBytes = { 0x905A0FEF, 0xBC53, 0x11DF, { 0x8c, 0x49, 0x00, 0x1e, 0x4f, 0xc6, 0x86, 0xda } };
static const GUID IID_AnyObject = { 0, 0, 0, { 0xc0, 0, 0, 0, 0, 0, 0, 0x46 } };
static const GUID IID_AsyncInformation = { 0x36, 0, 0, { 0xc0, 0, 0, 0, 0, 0, 0, 0x46 } };
static const GUID g_hidService = { 0x1812, 0x0000, 0x1000, { 0x80, 0x00, 0x00, 0x80, 0x5f, 0x9b, 0x34, 0xfb } };
static const GUID g_report = { 0x2A4D, 0x0000, 0x1000, { 0x80, 0x00, 0x00, 0x80, 0x5f, 0x9b, 0x34, 0xfb } };
#define SERVICE_HANDLE 0x0021
static const USHORT g_audioHandles[] = { 0x0040, 0x0043, 0x0046 }; // declarations of the reports 6, 7 and 8

typedef struct { UINT64 address, type; } ADDRESS;
typedef struct { GUID uuid; UINT32 kind, properties; USHORT handle, second; } ATTRIBUTE; // a service or a characteristic
C_ASSERT(sizeof(ATTRIBUTE) == 28);
typedef struct { UINT32 access, sharing; } OPEN_MODE;

// Calls a method by its offset in the table of the interface.
#define CALL(object, offset, types, ...) \
    (((HRESULT (STDMETHODCALLTYPE *) types)(*(void ***)(object))[(offset) / sizeof(void *)])((object), __VA_ARGS__))
#define FACTORY_CREATE 0x30
#define DEVICE_GET_SERVICES 0x58
#define DEVICE_OPEN_SERVICE 0x70
#define SESSION_GET_ATTRIBUTES 0x58
#define SESSION_OPEN_CHARACTERISTIC 0x60
#define ATTRIBUTES_GET_CHARACTERISTICS 0x48
#define CHARACTERISTIC_ADD_VALUE_CHANGED 0x58
#define CHARACTERISTIC_REMOVE_VALUE_CHANGED 0x60
#define RESULT_STATUS 0x30
#define RESULT_LIST 0x48
#define LIST_GET_AT 0x30
#define LIST_GET_SIZE 0x38
#define ASYNC_STATUS 0x38
#define OPERATION_GET_RESULTS 0x40
#define BUFFER_GET_LENGTH 0x38
#define BYTES_GET_DATA 0x18

typedef struct {
    void **table; // a COM delegate
    volatile LONG references;
    SRWLOCK lock;
    WDFDEVICE device; // NULL once unsubscribed
} HANDLER;

typedef struct {
    void *device, *session;
    HANDLER *handler;
    struct { void *characteristic; INT64 token; } subscriptions[ARRAYSIZE(g_audioHandles)];
    int count;
} CONNECTION;

static void Trace(const char *step, HRESULT hr)
{
    TraceLoggingWrite(g_trace, "Microphone", TraceLoggingString(step, "step"), TraceLoggingHResult(hr, "result"));
}

static void Release(void **object)
{
    if (*object) {
        ((IUnknown *)*object)->lpVtbl->Release(*object);
        *object = NULL;
    }
}

// Windows gives a new identifier to an interface that changes: one that still answers is the one we know.
static HRESULT Check(void **object, REFIID iid)
{
    void *known = NULL;
    HRESULT hr = *object ? ((IUnknown *)*object)->lpVtbl->QueryInterface(*object, iid, &known) : E_POINTER;
    Release(object);
    *object = known;
    return hr;
}

static HRESULT STDMETHODCALLTYPE HandlerQueryInterface(HANDLER *handler, REFIID iid, void **object)
{
    if (!IsEqualGUID(iid, &IID_AnyObject) && !IsEqualGUID(iid, &IID_ValueHandler)) {
        *object = NULL;
        return E_NOINTERFACE;
    }
    InterlockedIncrement(&handler->references);
    *object = handler;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE HandlerAddRef(HANDLER *handler)
{
    return InterlockedIncrement(&handler->references);
}

static ULONG STDMETHODCALLTYPE HandlerRelease(HANDLER *handler)
{
    LONG references = InterlockedDecrement(&handler->references);
    if (references == 0) {
        free(handler);
    }
    return references;
}

static HRESULT STDMETHODCALLTYPE HandlerInvoke(HANDLER *handler, void *sender, void *buffer, void *arguments)
{
    UINT32 length = 0;
    void *bytes = NULL;
    BYTE *data = NULL;

    UNREFERENCED_PARAMETER(sender);
    UNREFERENCED_PARAMETER(arguments);
    HRESULT hr = CALL(buffer, BUFFER_GET_LENGTH, (void *, UINT32 *), &length);
    if (SUCCEEDED(hr)) hr = ((IUnknown *)buffer)->lpVtbl->QueryInterface(buffer, &IID_BufferBytes, &bytes);
    if (SUCCEEDED(hr)) hr = CALL(bytes, BYTES_GET_DATA, (void *, BYTE **), &data);
    if (SUCCEEDED(hr)) {
        AcquireSRWLockShared(&handler->lock);
        if (handler->device) {
            InterlockedIncrement(&GetFilter(handler->device)->microphone.packets);
            PushAudio(handler->device, data, length);
        }
        ReleaseSRWLockShared(&handler->lock);
    }
    Release(&bytes);
    return S_OK;
}

static void *g_handlerTable[] = { (void *)HandlerQueryInterface, (void *)HandlerAddRef, (void *)HandlerRelease, (void *)HandlerInvoke };

// Waits for the result of an asynchronous operation, and releases the operation.
static HRESULT Await(void **operation, void **result)
{
    void *information = NULL;
    int status = 0; // started, completed, canceled, error
    HRESULT hr = *operation ? ((IUnknown *)*operation)->lpVtbl->QueryInterface(*operation, &IID_AsyncInformation, &information) : E_POINTER;

    for (int i = 0; SUCCEEDED(hr) && status == 0; i++) {
        hr = i < 500 ? CALL(information, ASYNC_STATUS, (void *, int *), &status) : HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        if (SUCCEEDED(hr) && status == 0) Sleep(20);
    }
    if (SUCCEEDED(hr)) {
        hr = status == 1 ? CALL(*operation, OPERATION_GET_RESULTS, (void *, void **), result) : E_FAIL;
    }
    Release(&information);
    Release(operation);
    return SUCCEEDED(hr) && !*result ? E_POINTER : hr;
}

static HRESULT AwaitList(void **operation, void **list, UINT32 *count)
{
    void *result = NULL;
    int status = -1;

    *count = 0;
    HRESULT hr = Await(operation, &result);
    if (SUCCEEDED(hr)) hr = CALL(result, RESULT_STATUS, (void *, int *), &status);
    if (SUCCEEDED(hr)) hr = status == 0 ? CALL(result, RESULT_LIST, (void *, void **), list) : E_FAIL;
    if (SUCCEEDED(hr) && !*list) hr = E_POINTER;
    if (SUCCEEDED(hr)) hr = CALL(*list, LIST_GET_SIZE, (void *, UINT32 *), count);
    Release(&result);
    return hr;
}

static HRESULT OpenDevice(CONNECTION *connection, UINT64 bluetoothAddress)
{
    HSTRING_HEADER header;
    HSTRING name = NULL;
    void *factory = NULL, *operation = NULL;
    ADDRESS address = { bluetoothAddress, 1 };

    HRESULT hr = WindowsCreateStringReference(g_className, ARRAYSIZE(g_className) - 1, &header, &name);
    if (SUCCEEDED(hr)) hr = name ? RoGetActivationFactory(name, &IID_DeviceFactory, &factory) : E_POINTER;
    if (SUCCEEDED(hr)) hr = CALL(factory, FACTORY_CREATE, (void *, ADDRESS *, UINT64, UINT64, void *, UINT32, void **), &address, 0, 0, NULL, 0, &operation);
    if (SUCCEEDED(hr)) hr = Await(&operation, &connection->device);
    if (SUCCEEDED(hr)) hr = Check(&connection->device, &IID_Device);
    Release(&factory);
    return hr;
}

static HRESULT OpenHidService(CONNECTION *connection)
{
    void *operation = NULL, *list = NULL;
    UINT32 count = 0;
    GUID uuid = g_hidService;
    ATTRIBUTE service = { 0 };
    OPEN_MODE mode = { 1, 1 }; // as HidOverGatt does

    HRESULT hr = CALL(connection->device, DEVICE_GET_SERVICES, (void *, GUID *, UINT32, void **), &uuid, 1, &operation);
    if (SUCCEEDED(hr)) hr = AwaitList(&operation, &list, &count);
    for (UINT32 i = 0; SUCCEEDED(hr) && i < count && service.handle != SERVICE_HANDLE; i++) {
        hr = CALL(list, LIST_GET_AT, (void *, UINT32, ATTRIBUTE *), i, &service);
    }
    if (SUCCEEDED(hr) && service.handle != SERVICE_HANDLE) hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    if (SUCCEEDED(hr)) hr = CALL(connection->device, DEVICE_OPEN_SERVICE, (void *, ATTRIBUTE *, OPEN_MODE, UINT32, void **), &service, mode, 0, &connection->session);
    if (SUCCEEDED(hr)) hr = Check(&connection->session, &IID_Session);
    Release(&list);
    return hr;
}

static HRESULT Subscribe(CONNECTION *connection, ATTRIBUTE *attribute)
{
    void *characteristic = NULL;
    INT64 token = 0;

    HRESULT hr = CALL(connection->session, SESSION_OPEN_CHARACTERISTIC, (void *, ATTRIBUTE *, void **), attribute, &characteristic);
    if (SUCCEEDED(hr)) hr = Check(&characteristic, &IID_Characteristic);
    if (SUCCEEDED(hr)) hr = CALL(characteristic, CHARACTERISTIC_ADD_VALUE_CHANGED, (void *, void *, INT64 *), connection->handler, &token);
    if (FAILED(hr)) {
        Release(&characteristic);
        return hr;
    }
    connection->subscriptions[connection->count].characteristic = characteristic;
    connection->subscriptions[connection->count++].token = token;
    return hr;
}

static HRESULT SubscribeAll(CONNECTION *connection, WDFDEVICE device)
{
    void *attributes = NULL, *operation = NULL, *list = NULL;
    UINT32 count = 0;
    GUID uuid = g_report;

    connection->handler = calloc(1, sizeof(HANDLER));
    if (!connection->handler) {
        return E_OUTOFMEMORY;
    }
    connection->handler->table = g_handlerTable;
    connection->handler->references = 1;
    connection->handler->device = device;
    InitializeSRWLock(&connection->handler->lock);

    HRESULT hr = CALL(connection->session, SESSION_GET_ATTRIBUTES, (void *, void **), &attributes);
    if (SUCCEEDED(hr) && !attributes) hr = E_POINTER;
    if (SUCCEEDED(hr)) hr = CALL(attributes, ATTRIBUTES_GET_CHARACTERISTICS, (void *, GUID *, UINT32, void **), &uuid, 1, &operation);
    if (SUCCEEDED(hr)) hr = AwaitList(&operation, &list, &count);
    for (UINT32 i = 0; SUCCEEDED(hr) && i < count; i++) {
        ATTRIBUTE attribute = { 0 };
        hr = CALL(list, LIST_GET_AT, (void *, UINT32, ATTRIBUTE *), i, &attribute);
        for (int k = 0; SUCCEEDED(hr) && k < ARRAYSIZE(g_audioHandles); k++) {
            if (attribute.handle == g_audioHandles[k] && connection->count < ARRAYSIZE(connection->subscriptions)) {
                hr = Subscribe(connection, &attribute);
                break;
            }
        }
    }
    if (SUCCEEDED(hr) && connection->count != ARRAYSIZE(g_audioHandles)) hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    Release(&list);
    Release(&attributes);
    return hr;
}

static void Disconnect(CONNECTION *connection)
{
    if (connection->handler) { // no packet after this
        AcquireSRWLockExclusive(&connection->handler->lock);
        connection->handler->device = NULL;
        ReleaseSRWLockExclusive(&connection->handler->lock);
    }
    while (connection->count > 0) {
        void **characteristic = &connection->subscriptions[--connection->count].characteristic;
        CALL(*characteristic, CHARACTERISTIC_REMOVE_VALUE_CHANGED, (void *, INT64), connection->subscriptions[connection->count].token);
        Release(characteristic);
    }
    if (connection->handler) {
        HandlerRelease(connection->handler);
        connection->handler = NULL;
    }
    Release(&connection->session);
    Release(&connection->device);
}

static HRESULT Connect(CONNECTION *connection, WDFDEVICE device, UINT64 address)
{
    HRESULT hr = OpenDevice(connection, address);
    Trace("device", hr);
    if (SUCCEEDED(hr)) {
        hr = OpenHidService(connection);
        Trace("service", hr);
    }
    if (SUCCEEDED(hr)) {
        hr = SubscribeAll(connection, device);
        Trace("subscriptions", hr);
    }
    if (FAILED(hr)) {
        Disconnect(connection);
    }
    return hr;
}

// Counts the attempts that never ended, that is crashes of the driver, in the registry.
// After three in a row the filter gives up the microphone, until it or Windows is updated.
#define MAX_CRASHES 3
static DECLARE_CONST_UNICODE_STRING(g_attemptsName, L"MicrophoneAttempts");
static DECLARE_CONST_UNICODE_STRING(g_buildName, L"MicrophoneBuild");

static ULONG CurrentBuild(void)
{
    const IMAGE_NT_HEADERS *headers = (const IMAGE_NT_HEADERS *)((const BYTE *)&__ImageBase + __ImageBase.e_lfanew);
    DWORD revision = 0, size = sizeof(revision);
    RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"UBR", RRF_RT_REG_DWORD, NULL, &revision, &size);
    return headers->FileHeader.TimeDateStamp ^ (revision << 16);
}

static WDFKEY OpenKey(WDFDEVICE device)
{
    WDFKEY key = NULL;
    NTSTATUS status = WdfDeviceOpenRegistryKey(device, PLUGPLAY_REGKEY_DEVICE | WDF_REGKEY_DEVICE_SUBKEY, KEY_READ | KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(status)) {
        Trace("registry", HRESULT_FROM_NT(status));
        return NULL;
    }
    return key;
}

static BOOLEAN BeginAttempt(WDFDEVICE device)
{
    ULONG attempts = 0, build = 0;
    WDFKEY key = OpenKey(device);
    if (!key) {
        return FALSE; // without a way to notice crashes, better not to risk the buttons
    }
    if (!NT_SUCCESS(WdfRegistryQueryULong(key, &g_buildName, &build)) || build != CurrentBuild() ||
        !NT_SUCCESS(WdfRegistryQueryULong(key, &g_attemptsName, &attempts))) {
        attempts = 0;
    }
    BOOLEAN allowed = attempts < MAX_CRASHES &&
        NT_SUCCESS(WdfRegistryAssignULong(key, &g_buildName, CurrentBuild())) &&
        NT_SUCCESS(WdfRegistryAssignULong(key, &g_attemptsName, attempts + 1));
    WdfRegistryClose(key);
    return allowed;
}

static void EndAttempt(WDFDEVICE device)
{
    WDFKEY key = OpenKey(device);
    if (key) {
        NTSTATUS status = WdfRegistryAssignULong(key, &g_attemptsName, 0);
        if (!NT_SUCCESS(status)) {
            Trace("registry", HRESULT_FROM_NT(status));
        }
        WdfRegistryClose(key);
    }
}

static BOOLEAN TryConnect(CONNECTION *connection, WDFDEVICE device, UINT64 address, BOOLEAN *disabled)
{
    if (!BeginAttempt(device)) {
        Trace("disabled", E_ABORT);
        *disabled = TRUE;
        return FALSE;
    }
    HRESULT hr;
    __try {
        hr = Connect(connection, device, address);
#pragma warning(suppress: 6320) // whatever the interface does, the buttons go on
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        hr = HRESULT_FROM_NT(GetExceptionCode());
        Trace("exception", hr);
        *disabled = TRUE; // the attempt stays counted
        return FALSE;
    }
    EndAttempt(device);
    return SUCCEEDED(hr);
}

static void Listen(WDFDEVICE device, UINT64 address)
{
    MICROPHONE *microphone = &GetFilter(device)->microphone;
    HANDLE events[] = { microphone->stop, microphone->wake };
    CONNECTION connection = { 0 };
    BOOLEAN disabled = FALSE, connected = FALSE;
    int failures = 0;
    DWORD delay = 2000; // HidOverGatt first

    while (!disabled) {
        DWORD event = WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, delay);
        if (event == WAIT_OBJECT_0) {
            break;
        }
        if (event == WAIT_OBJECT_0 + 1 && connected && !InterlockedExchange(&microphone->reconnect, FALSE)) {
            // The microphone was started: packets must come, or the subscriptions were lost.
            LONG packets = microphone->packets;
            if (WaitForSingleObject(microphone->stop, 700) == WAIT_OBJECT_0) {
                break;
            }
            if (microphone->packets != packets) {
                continue;
            }
            Trace("silent", S_FALSE);
        }
        Disconnect(&connection);
        connected = TryConnect(&connection, device, address, &disabled);
        failures = connected ? 0 : failures + 1;
        delay = connected || failures >= 12 ? INFINITE : 5000; // then wait to be woken
    }
    if (!disabled) {
        Disconnect(&connection);
    }
}

static DWORD WINAPI MicrophoneThread(void *context)
{
    WDFDEVICE device = (WDFDEVICE)context;
    const WCHAR *mark = wcschr(GetFilter(device)->microphone.parent, L'_'); // BTHLE\Dev_<address>\...
    UINT64 address = mark ? wcstoull(mark + 1, NULL, 16) : 0;

    HRESULT hr = address ? RoInitialize(RO_INIT_MULTITHREADED) : E_INVALIDARG;
    Trace("start", hr);
    if (SUCCEEDED(hr)) {
        Listen(device, address);
        RoUninitialize();
    }
    return 0;
}

void MicrophoneInit(WDFDEVICE device)
{
    MICROPHONE *microphone = &GetFilter(device)->microphone;
    WDF_DEVICE_PROPERTY_DATA property;
    DEVPROPTYPE type;
    ULONG size;

    WDF_DEVICE_PROPERTY_DATA_INIT(&property, &DEVPKEY_Device_Parent);
    if (!NT_SUCCESS(WdfDeviceQueryPropertyEx(device, &property, sizeof(microphone->parent) - sizeof(WCHAR), microphone->parent, &size, &type))) {
        return;
    }
    microphone->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    microphone->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (microphone->stop && microphone->wake) {
        microphone->thread = CreateThread(NULL, 0, MicrophoneThread, device, 0, NULL);
    }
}

void MicrophoneWake(WDFDEVICE device, BOOLEAN reconnect)
{
    MICROPHONE *microphone = &GetFilter(device)->microphone;
    if (reconnect) {
        InterlockedExchange(&microphone->reconnect, TRUE);
    }
    if (microphone->wake) {
        SetEvent(microphone->wake);
    }
}

void MicrophoneCleanup(WDFDEVICE device)
{
    MICROPHONE *microphone = &GetFilter(device)->microphone;
    if (microphone->thread) {
        SetEvent(microphone->stop);
        WaitForSingleObject(microphone->thread, INFINITE);
        CloseHandle(microphone->thread);
        microphone->thread = NULL;
    }
    if (microphone->wake) {
        CloseHandle(microphone->wake);
        microphone->wake = NULL;
    }
    if (microphone->stop) {
        CloseHandle(microphone->stop);
        microphone->stop = NULL;
    }
}
