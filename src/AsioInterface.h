// AsioInterface.h - ASIO 2.3 interface declarations.
//
// Reproduced here so the project builds without vendoring the Steinberg SDK.
// Vtable order is fixed by ASIO 2.3 and must not be reordered.
//
// CRITICAL: IASIO derives from IUnknown. Hosts (JUCE, and therefore TONE3000
// and most modern standalone guitar processors) hold the object returned by
// IClassFactory::CreateInstance as an IUnknown and call Release() on it. If the
// three COM lifetime methods do not occupy the first three vtable slots,
// Release() lands on init() and the host dies with an access violation.
#pragma once

#include <unknwn.h>
#include <cstdint>

typedef long ASIOBool;
typedef unsigned long ASIOError;
typedef double ASIOSampleRate;
typedef long ASIOUnknown;

struct ASIOSamples { unsigned long hi; unsigned long lo; };
struct ASIOTimeStamp { unsigned long hi; unsigned long lo; };

enum ASIOSampleType {
    ASIOSTInt16MSB = 0, ASIOSTInt24MSB = 1, ASIOSTInt32MSB = 2,
    ASIOSTFloat32MSB = 3, ASIOSTFloat64MSB = 4,
    ASIOSTInt32MSB16 = 8, ASIOSTInt32MSB18 = 9, ASIOSTInt32MSB20 = 10, ASIOSTInt32MSB24 = 11,
    ASIOSTInt16LSB = 16, ASIOSTInt24LSB = 17, ASIOSTInt32LSB = 18,
    ASIOSTFloat32LSB = 19, ASIOSTFloat64LSB = 20,
    ASIOSTInt32LSB16 = 24, ASIOSTInt32LSB18 = 25, ASIOSTInt32LSB20 = 26, ASIOSTInt32LSB24 = 27,
    ASIOSTDSDInt8LSB1 = 32, ASIOSTDSDInt8MSB1 = 33, ASIOSTDSDInt8NER8 = 40,
    ASIOSTLastEntry
};

const ASIOBool ASIOFalse = 0;
const ASIOBool ASIOTrue  = 1;

const ASIOError ASE_OK               = 0;
const ASIOError ASE_SUCCESS          = 0x3f4847a0;
const ASIOError ASE_NotPresent       = (ASIOError)-1000;
const ASIOError ASE_HWMalfunction    = (ASIOError)-999;
const ASIOError ASE_InvalidParameter = (ASIOError)-998;
const ASIOError ASE_InvalidMode      = (ASIOError)-997;
const ASIOError ASE_SPNotAdvancing   = (ASIOError)-996;
const ASIOError ASE_NoClock          = (ASIOError)-995;
const ASIOError ASE_NoMemory         = (ASIOError)-994;

enum ASIOMessageSelector {
    kAsioSelectorSupported = 1, kAsioEngineVersion = 2, kAsioResetRequest = 3,
    kAsioBufferSizeChange = 4, kAsioResyncRequest = 5, kAsioLatenciesChanged = 6,
    kAsioSupportsTimeInfo = 7, kAsioSupportsTimeCode = 8, kAsioMMCCommand = 9,
    kAsioSupportsInputMonitor = 10, kAsioNumMessageSelectors
};

// ---- ASIO 2.x time info -------------------------------------------------
//
// These declarations are transcribed from the Steinberg ASIO SDK asio.h.
// The exact field TYPES matter, not just the order: a host reads
// timeInfo.samplePosition.hi and .lo as two 32-bit halves, so declaring the
// field as a plain long long puts the halves the wrong way round and the host
// computes a garbage transport position. That is silent - no error code, no
// crash - and the symptom is a transport that never rolls: MIDI does not play
// back and a record pass creates an empty file, while direct monitoring keeps
// working.
typedef enum AsioTimeInfoFlags {
    kSystemTimeValid      = 1,        // must always be valid
    kSamplePositionValid  = 1 << 1,   // must always be valid
    kSampleRateValid      = 1 << 2,
    kSpeedValid           = 1 << 3,
    kSampleRateChanged    = 1 << 4,
    kClockSourceChanged   = 1 << 5
} AsioTimeInfoFlags;

typedef enum ASIOTimeCodeFlags {
    kTcValid      = 1,
    kTcRunning    = 1 << 1,
    kTcReverse    = 1 << 2,
    kTcOnspeed    = 1 << 3,
    kTcStill      = 1 << 4,
    kTcSpeedValid = 1 << 8
} ASIOTimeCodeFlags;

struct ASIOTimeCode {
    double speed;                 // speed relation (fraction of nominal speed)
    ASIOSamples timeCodeSamples;  // time in samples
    unsigned long flags;          // ASIOTimeCodeFlags
    char future[64];
};

struct AsioTimeInfo {
    double speed;                 // absolute speed (1. = nominal)
    ASIOTimeStamp systemTime;     // in nanoseconds, derived from timeGetTime() on Windows
    ASIOSamples samplePosition;   // sample position, as hi/lo halves
    ASIOSampleRate sampleRate;    // current rate
    unsigned long flags;          // AsioTimeInfoFlags
    char reserved;
};

struct ASIOTime {                 // both input/output
    long reserved[4];             // must be 0
    AsioTimeInfo timeInfo;        // required
    ASIOTimeCode timeCode;        // optional, evaluated if (timeCode.flags & kTcValid)
};


struct ASIOBufferInfo {
    ASIOBool isInput;
    long channelNum;
    void* buffers[2];
};

struct ASIOChannelInfo {
    long channel;
    ASIOBool isInput;
    ASIOBool isActive;
    long channelGroup;
    ASIOSampleType type;
    char name[32];
};

struct ASIOClockSource {
    long index;
    long associatedChannel;
    long associatedGroup;
    ASIOBool isCurrentSource;
    char name[32];
};

struct ASIOCallbacks {
    void (*bufferSwitch)(long doubleBufferIndex, ASIOBool directProcess);
    void (*sampleRateDidChange)(ASIOSampleRate sRate);
    long (*asioMessage)(long selector, long value, void* message, double* opt);
    ASIOTime* (*bufferSwitchTimeInfo)(ASIOTime* params, long doubleBufferIndex,
                                      ASIOBool directProcess);
};

// Pure COM interface: no virtual destructor. A dtor slot would shift the
// vtable relative to the Steinberg SDK that MSVC hosts (Audition) compile
// against, and the probe then fails as "(Not working)".
class IASIO : public IUnknown {
public:
    virtual ASIOBool init(void* sysHandle) = 0;
    virtual void getDriverName(char* name) = 0;
    virtual long getDriverVersion() = 0;
    // Steinberg name/signature: char buffer, not an ASIOError*.
    virtual void getErrorMessage(char* string) = 0;
    virtual ASIOError start() = 0;
    virtual ASIOError stop() = 0;
    virtual ASIOError getChannels(long* numInputChannels, long* numOutputChannels) = 0;
    virtual ASIOError getLatencies(long* inputLatency, long* outputLatency) = 0;
    virtual ASIOError getBufferSize(long* minSize, long* maxSize, long* preferredSize,
                                    long* granularity) = 0;
    virtual ASIOError canSampleRate(ASIOSampleRate sampleRate) = 0;
    virtual ASIOError getSampleRate(ASIOSampleRate* sampleRate) = 0;
    virtual ASIOError setSampleRate(ASIOSampleRate sampleRate) = 0;
    virtual ASIOError getClockSources(ASIOClockSource* clocks, long* numSources) = 0;
    virtual ASIOError setClockSource(long reference) = 0;
    virtual ASIOError getSamplePosition(ASIOSamples* sPos, ASIOTimeStamp* tStamp) = 0;
    virtual ASIOError getChannelInfo(ASIOChannelInfo* info) = 0;
    virtual ASIOError createBuffers(ASIOBufferInfo* bufferInfos, long numChannels,
                                    long bufferSize, ASIOCallbacks* callbacks) = 0;
    virtual ASIOError disposeBuffers() = 0;
    virtual ASIOError controlPanel() = 0;
    virtual ASIOError future(long selector, void* opt) = 0;
    virtual ASIOError outputReady() = 0;
};
