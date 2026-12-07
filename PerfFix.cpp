// PerfFix.asi — оптимизация GTA San Andreas 1.0 US для SA-MP и CRMP.
// Грузится любым ASI Loader'ом. Настройки (необязательно) — в PerfFix.ini рядом с .asi.
//
// [Main]
//   - разрешает процессу все ядра (affinity), поднимает приоритет;
//   - отключает энергосбережение Windows для игры (Power Throttling / EcoQoS);
//   - включает точный системный таймер 1 мс (ровнее кадры);
//   - поднимает лимит памяти стриминга;
//   - ставит FPS-лимит и убирает лишнюю задержку в главном цикле.
//
// [Physics] — отвязка физики от FPS (версия 0.2, экспериментальная)
//   - CGame::Process (вся логика и физика) вызывается с фиксированной частотой PhysicsHz,
//     сколько бы кадров ни рисовалось;
//   - между шагами физики положения машин, людей, объектов и камеры плавно
//     интерполируются, поэтому картинка остаётся плавной на любом FPS.
//
// Патчи памяти игры применяются только к gta_sa.exe 1.0 US (на нём же работает CRMP).

#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <cstdio>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <cmath>

#define PERFFIX_VERSION "0.2"

// ============================================================================
// Адреса gta_sa.exe 1.0 US
// ============================================================================
static const uintptr_t ADDR_VERSION_CHECK = 0x82457C; // == 0x94BF у 1.0 US
static const uintptr_t ADDR_GAME_STATE    = 0xC8D4C0; // gGameState, 9 = игра запущена
static const uintptr_t ADDR_MAX_FPS       = 0xC1704C; // RsGlobal.maxFPS
static const uintptr_t ADDR_FRAME_LIMITER = 0xBA6794; // пункт меню «Frame Limiter»
static const uintptr_t ADDR_IDLE_DELAY    = 0x53E94C; // задержка 14 мс в Idle()
static const uintptr_t ADDR_STREAM_MEMORY = 0x8A5A80; // CStreaming::ms_memoryAvailable

static const uintptr_t ADDR_IDLE          = 0x53E920; // Idle() — главный цикл кадра
static const uintptr_t ADDR_IDLE_END      = 0x53EC00; // граница поиска вызова внутри Idle
static const uintptr_t ADDR_CGAME_PROCESS = 0x53BEE0; // CGame::Process()

static const uintptr_t ADDR_TIMESTEP            = 0xB7CB5C; // CTimer::ms_fTimeStep (1.0 = 20 мс)
static const uintptr_t ADDR_TIMESTEP_NONCLIPPED = 0xB7CB58; // CTimer::ms_fTimeStepNonClipped
static const uintptr_t ADDR_OLD_TIMESTEP        = 0xB7CB54; // CTimer::ms_fOldTimeStep
static const uintptr_t ADDR_FRAME_COUNTER       = 0xB7CB4C; // CTimer::m_FrameCounter
static const uintptr_t ADDR_CODE_PAUSE          = 0xB7CB48; // CTimer::m_CodePause
static const uintptr_t ADDR_USER_PAUSE          = 0xB7CB49; // CTimer::m_UserPause
static const uintptr_t ADDR_MENU_ACTIVE         = 0xBA67A4; // FrontEndMenuManager.m_bMenuActive

static const uintptr_t ADDR_RW_CAMERA     = 0xC1703C; // Scene.camera (RwCamera*)
static const uintptr_t ADDR_PED_POOL      = 0xB74490; // CPools::ms_pPedPool
static const uintptr_t ADDR_VEHICLE_POOL  = 0xB74494; // CPools::ms_pVehiclePool
static const uintptr_t ADDR_OBJECT_POOL   = 0xB7449C; // CPools::ms_pObjectPool
static const uintptr_t ADDR_RW_FRAME_UPDATE_OBJECTS = 0x7F0910; // RwFrameUpdateObjects

// ============================================================================
// Настройки и лог
// ============================================================================
struct Config {
    int fps;                  // 0 = не трогать
    int forceFps;
    int removeFrameDelay;
    int streamingMemoryMB;    // 0 = не трогать
    int useAllCores;
    int priority;             // 0 = обычный, 1 = выше обычного, 2 = высокий
    int disablePowerThrottle;
    int timerResolution1ms;

    int physicsEnabled;
    int physicsHz;
    int interpolation;
    int maxStepsPerFrame;
    int interpolateCamera;
    int statsLog;
};

static Config g_cfg;
static char   g_iniPath[MAX_PATH];
static char   g_logPath[MAX_PATH];

static void Log(const char* fmt, ...)
{
    FILE* f = fopen(g_logPath, "a");
    if (!f) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(f, "[%02d:%02d:%02d] ", t.wHour, t.wMinute, t.wSecond);
    va_list args;
    va_start(args, fmt);
    vfprintf(f, fmt, args);
    va_end(args);
    fputc('\n', f);
    fclose(f);
}

static int ReadInt(const char* section, const char* key, int def)
{
    return (int)GetPrivateProfileIntA(section, key, def, g_iniPath);
}

static int Clamp(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static void LoadConfig()
{
    g_cfg.fps                  = Clamp(ReadInt("Main", "FPS", 100), 0, 1000);
    g_cfg.forceFps             = ReadInt("Main", "ForceFPS", 1);
    g_cfg.removeFrameDelay     = ReadInt("Main", "RemoveFrameDelay", 1);
    g_cfg.streamingMemoryMB    = Clamp(ReadInt("Main", "StreamingMemoryMB", 512), 0, 1024);
    g_cfg.useAllCores          = ReadInt("Main", "UseAllCores", 1);
    g_cfg.priority             = Clamp(ReadInt("Main", "Priority", 1), 0, 2);
    g_cfg.disablePowerThrottle = ReadInt("Main", "DisablePowerThrottling", 1);
    g_cfg.timerResolution1ms   = ReadInt("Main", "TimerResolution1ms", 1);

    g_cfg.physicsEnabled    = ReadInt("Physics", "Enabled", 1);
    g_cfg.physicsHz         = Clamp(ReadInt("Physics", "PhysicsHz", 30), 20, 120);
    g_cfg.interpolation     = ReadInt("Physics", "Interpolation", 1);
    g_cfg.maxStepsPerFrame  = Clamp(ReadInt("Physics", "MaxStepsPerFrame", 4), 1, 10);
    g_cfg.interpolateCamera = ReadInt("Physics", "InterpolateCamera", 1);
    g_cfg.statsLog          = ReadInt("Physics", "StatsLog", 1);
}

// ============================================================================
// Работа с памятью
// ============================================================================
static bool IsReadable(uintptr_t addr, size_t size)
{
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery((void*)addr, &mbi, sizeof(mbi))) return false;
    if (mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    return addr + size <= (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
}

template <class T>
static bool WriteMem(uintptr_t addr, T value)
{
    DWORD old;
    if (!VirtualProtect((void*)addr, sizeof(T), PAGE_EXECUTE_READWRITE, &old)) return false;
    *(volatile T*)addr = value;
    VirtualProtect((void*)addr, sizeof(T), old, &old);
    FlushInstructionCache(GetCurrentProcess(), (void*)addr, sizeof(T));
    return true;
}

template <class T> static inline T& Mem(uintptr_t addr) { return *(T*)addr; }

static bool IsGtaSa10US()
{
    if ((uintptr_t)GetModuleHandleA(NULL) != 0x400000) return false;
    if (!IsReadable(ADDR_VERSION_CHECK, 4)) return false;
    return *(uint32_t*)ADDR_VERSION_CHECK == 0x94BF;
}

// ============================================================================
// Система: ядра, приоритет, энергосбережение, таймер
// ============================================================================
struct PowerThrottlingState { ULONG Version, ControlMask, StateMask; };
typedef BOOL (WINAPI* SetProcessInformation_t)(HANDLE, int, LPVOID, DWORD);
typedef UINT (WINAPI* timeBeginPeriod_t)(UINT);

static void ApplySystemTweaks()
{
    HANDLE proc = GetCurrentProcess();

    if (g_cfg.useAllCores) {
        DWORD_PTR procMask = 0, sysMask = 0;
        if (GetProcessAffinityMask(proc, &procMask, &sysMask) && procMask != sysMask) {
            if (SetProcessAffinityMask(proc, sysMask))
                Log("[ok] Ядра: маска 0x%llX -> 0x%llX", (unsigned long long)procMask, (unsigned long long)sysMask);
            else
                Log("[!!] Не удалось выставить affinity (ошибка %lu)", GetLastError());
        } else {
            Log("[ok] Ядра: процессу уже доступны все (маска 0x%llX)", (unsigned long long)sysMask);
        }
    }

    if (g_cfg.priority > 0) {
        DWORD cls = g_cfg.priority >= 2 ? HIGH_PRIORITY_CLASS : ABOVE_NORMAL_PRIORITY_CLASS;
        Log(SetPriorityClass(proc, cls) ? "[ok] Приоритет процесса поднят" : "[!!] Не удалось поднять приоритет");
    }

    if (g_cfg.disablePowerThrottle) {
        auto setInfo = (SetProcessInformation_t)GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetProcessInformation");
        if (setInfo) {
            PowerThrottlingState st = { 1, 0x1 | 0x4, 0 }; // EXECUTION_SPEED | IGNORE_TIMER_RESOLUTION = выкл
            Log(setInfo(proc, 4 /*ProcessPowerThrottling*/, &st, sizeof(st))
                ? "[ok] Энергосбережение (EcoQoS) для игры отключено"
                : "[--] Power Throttling: система не поддерживает");
        }
    }

    if (g_cfg.timerResolution1ms) {
        if (HMODULE winmm = LoadLibraryA("winmm.dll")) {
            auto tbp = (timeBeginPeriod_t)GetProcAddress(winmm, "timeBeginPeriod");
            if (tbp && tbp(1) == 0) Log("[ok] Таймер Windows: 1 мс");
        }
    }
}

// ============================================================================
// Игра: FPS, задержка кадра, стриминг
// ============================================================================
static void ApplyStreamingMemory()
{
    if (g_cfg.streamingMemoryMB <= 0) return;
    uint32_t bytes = (uint32_t)g_cfg.streamingMemoryMB * 1024u * 1024u;
    if (Mem<uint32_t>(ADDR_STREAM_MEMORY) < bytes && WriteMem<uint32_t>(ADDR_STREAM_MEMORY, bytes))
        Log("[ok] Память стриминга: %d МБ", g_cfg.streamingMemoryMB);
}

static void ApplyFps()
{
    if (g_cfg.fps <= 0) return;
    if (Mem<int>(ADDR_MAX_FPS) != g_cfg.fps) WriteMem<int>(ADDR_MAX_FPS, g_cfg.fps);
    if (Mem<uint8_t>(ADDR_FRAME_LIMITER) != 1) WriteMem<uint8_t>(ADDR_FRAME_LIMITER, 1);
}

static void ApplyFrameDelay()
{
    if (!g_cfg.removeFrameDelay) return;
    uint8_t cur = Mem<uint8_t>(ADDR_IDLE_DELAY);
    if (cur == 14) {
        if (WriteMem<uint8_t>(ADDR_IDLE_DELAY, 0)) Log("[ok] Задержка кадра 14 мс убрана");
    } else if (cur != 0) {
        Log("[--] Задержка кадра: неожиданный байт 0x%02X, пропускаю", cur);
    }
}

// ============================================================================
// Физика: фиксированный шаг + интерполяция
// ============================================================================

// --- структуры RenderWare ---
struct RwV3d { float x, y, z; };
struct RwMatrix {
    RwV3d right; uint32_t flags;
    RwV3d up;    uint32_t pad1;
    RwV3d at;    uint32_t pad2;
    RwV3d pos;   uint32_t pad3;
};
static const size_t RWFRAME_MODELLING = 0x10; // RwFrame::modelling
static const size_t RWOBJECT_PARENT   = 0x04; // RwObject::parent (кадр объекта)
static const uint8_t RW_ATOMIC = 1, RW_CLUMP = 2, RW_CAMERA = 4;

// --- структуры игры ---
struct GamePool { uint8_t* objects; uint8_t* byteMap; int size; int firstFree; };
static const size_t ENTITY_RWOBJECT = 0x18; // CEntity::m_pRwObject
static const size_t ENTITY_TYPE     = 0x36; // CEntity::m_nType (младшие 3 бита)
static const uint8_t ENTITY_VEHICLE = 2, ENTITY_PED = 3, ENTITY_OBJECT = 4;

typedef void*(__cdecl* RwFrameUpdateObjects_t)(void*);
typedef void (__cdecl* GameProcess_t)();

static RwFrameUpdateObjects_t RwFrameUpdateObjects = (RwFrameUpdateObjects_t)ADDR_RW_FRAME_UPDATE_OBJECTS;
static GameProcess_t g_origProcess = (GameProcess_t)ADDR_CGAME_PROCESS;
static uintptr_t     g_callSite    = 0;

// --- интерполяция матриц ---
static const float TELEPORT_DIST = 8.0f;  // метров за один шаг физики — дальше считаем телепортом

struct Quat { float x, y, z, w; };

static float Len(const RwV3d& v) { return sqrtf(v.x * v.x + v.y * v.y + v.z * v.z); }
static RwV3d Lerp(const RwV3d& a, const RwV3d& b, float t)
{
    RwV3d r = { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t };
    return r;
}

static Quat MatToQuat(const RwMatrix& m)
{
    float m00 = m.right.x, m01 = m.right.y, m02 = m.right.z;
    float m10 = m.up.x,    m11 = m.up.y,    m12 = m.up.z;
    float m20 = m.at.x,    m21 = m.at.y,    m22 = m.at.z;
    float tr = m00 + m11 + m22;
    Quat q;
    if (tr > 0.0f) {
        float s = sqrtf(tr + 1.0f) * 2.0f;
        q.w = 0.25f * s; q.x = (m12 - m21) / s; q.y = (m20 - m02) / s; q.z = (m01 - m10) / s;
    } else if (m00 > m11 && m00 > m22) {
        float s = sqrtf(1.0f + m00 - m11 - m22) * 2.0f;
        q.w = (m12 - m21) / s; q.x = 0.25f * s; q.y = (m01 + m10) / s; q.z = (m20 + m02) / s;
    } else if (m11 > m22) {
        float s = sqrtf(1.0f + m11 - m00 - m22) * 2.0f;
        q.w = (m20 - m02) / s; q.x = (m01 + m10) / s; q.y = 0.25f * s; q.z = (m12 + m21) / s;
    } else {
        float s = sqrtf(1.0f + m22 - m00 - m11) * 2.0f;
        q.w = (m01 - m10) / s; q.x = (m20 + m02) / s; q.y = (m12 + m21) / s; q.z = 0.25f * s;
    }
    return q;
}

static void QuatToMat(const Quat& q, RwMatrix& m)
{
    float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    m.right.x = 1 - 2 * (yy + zz); m.right.y = 2 * (xy + wz);     m.right.z = 2 * (xz - wy);
    m.up.x    = 2 * (xy - wz);     m.up.y    = 1 - 2 * (xx + zz); m.up.z    = 2 * (yz + wx);
    m.at.x    = 2 * (xz + wy);     m.at.y    = 2 * (yz - wx);     m.at.z    = 1 - 2 * (xx + yy);
}

static bool IsUnitAxis(const RwV3d& v) { float l = Len(v); return l > 0.98f && l < 1.02f; }

// Возвращает false, если интерполировать нельзя (телепорт / резкая смена камеры).
static bool InterpolateMatrix(const RwMatrix& a, const RwMatrix& b, float t, RwMatrix& out, bool isCamera)
{
    RwV3d d = { b.pos.x - a.pos.x, b.pos.y - a.pos.y, b.pos.z - a.pos.z };
    if (Len(d) > TELEPORT_DIST) return false;
    if (isCamera) {
        float dot = a.at.x * b.at.x + a.at.y * b.at.y + a.at.z * b.at.z;
        if (dot < 0.7f) return false; // склейка/переключение камеры
    }

    out = b; // flags и pad — от текущей матрицы
    out.pos = Lerp(a.pos, b.pos, t);

    if (IsUnitAxis(a.right) && IsUnitAxis(a.up) && IsUnitAxis(a.at) &&
        IsUnitAxis(b.right) && IsUnitAxis(b.up) && IsUnitAxis(b.at)) {
        Quat qa = MatToQuat(a), qb = MatToQuat(b);
        float dot = qa.x * qb.x + qa.y * qb.y + qa.z * qb.z + qa.w * qb.w;
        if (dot < 0) { qb.x = -qb.x; qb.y = -qb.y; qb.z = -qb.z; qb.w = -qb.w; }
        Quat q = { qa.x + (qb.x - qa.x) * t, qa.y + (qb.y - qa.y) * t,
                   qa.z + (qb.z - qa.z) * t, qa.w + (qb.w - qa.w) * t };
        float l = sqrtf(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
        if (l < 1e-6f) return false;
        q.x /= l; q.y /= l; q.z /= l; q.w /= l;
        QuatToMat(q, out);
    } else {
        // матрица с масштабом — просто линейно
        out.right = Lerp(a.right, b.right, t);
        out.up    = Lerp(a.up, b.up, t);
        out.at    = Lerp(a.at, b.at, t);
    }
    return true;
}

// --- слежение за объектами ---
struct Slot {
    void*    owner;   // сущность (или RwCamera для камеры)
    uint8_t* frame;   // RwFrame*
    RwMatrix prev, curr, applied;
    bool hasPrev, hasCurr, isApplied;
};

enum PoolState { POOL_UNCHECKED, POOL_OK, POOL_DISABLED };

struct TrackedPool {
    const char* name;
    uintptr_t   poolPtrAddr;
    uint32_t    stride;      // размер элемента пула
    uint8_t     entityType;
    Slot*       slots;
    int         count;
    PoolState   state;
};

static TrackedPool g_pools[] = {
    { "люди",    ADDR_PED_POOL,     0x7C4, ENTITY_PED,     nullptr, 0, POOL_UNCHECKED },
    { "машины",  ADDR_VEHICLE_POOL, 0xA18, ENTITY_VEHICLE, nullptr, 0, POOL_UNCHECKED },
    { "объекты", ADDR_OBJECT_POOL,  0x19C, ENTITY_OBJECT,  nullptr, 0, POOL_UNCHECKED },
};
static const int POOL_COUNT = sizeof(g_pools) / sizeof(g_pools[0]);
static Slot g_cameraSlot;

static inline RwMatrix* FrameMatrix(uint8_t* frame) { return (RwMatrix*)(frame + RWFRAME_MODELLING); }

static inline bool InGameImage(uintptr_t p) { return p >= 0x401000 && p < 0x1000000; }

// Быстрая проверка живой сущности, вызывается каждый кадр.
static uint8_t* EntityFrame(uint8_t* ent, uint8_t type)
{
    if ((ent[ENTITY_TYPE] & 7) != type) return nullptr;
    if (!InGameImage(*(uintptr_t*)ent)) return nullptr; // vtable
    uint8_t* rw = *(uint8_t**)(ent + ENTITY_RWOBJECT);
    if (!rw || (rw[0] != RW_ATOMIC && rw[0] != RW_CLUMP)) return nullptr;
    return *(uint8_t**)(rw + RWOBJECT_PARENT);
}

// Однократная тщательная проверка: верны ли размер элемента и смещения для этого пула.
static void ValidatePool(TrackedPool& tp, GamePool* pool)
{
    int checked = 0, maxIndex = -1;
    for (int i = 0; i < pool->size && i < 64; ++i) {
        if (pool->byteMap[i] & 0x80) continue;
        uint8_t* ent = pool->objects + (size_t)i * tp.stride;
        if (!IsReadable((uintptr_t)ent, ENTITY_TYPE + 1)) {
            tp.state = POOL_DISABLED;
            Log("[!!] Интерполяция «%s» отключена: слот %d за пределами памяти (шаг 0x%X)", tp.name, i, tp.stride);
            return;
        }
        bool ok = (ent[ENTITY_TYPE] & 7) == tp.entityType
               && InGameImage(*(uintptr_t*)ent);
        uint8_t* rw = ok ? *(uint8_t**)(ent + ENTITY_RWOBJECT) : nullptr;
        if (ok && rw) {
            ok = IsReadable((uintptr_t)rw, 8) && (rw[0] == RW_ATOMIC || rw[0] == RW_CLUMP);
            uint8_t* frame = ok ? *(uint8_t**)(rw + RWOBJECT_PARENT) : nullptr;
            ok = ok && frame && IsReadable((uintptr_t)frame, RWFRAME_MODELLING + sizeof(RwMatrix));
        }
        if (!ok) {
            tp.state = POOL_DISABLED;
            Log("[!!] Интерполяция «%s» отключена: проверка слота %d не прошла (тип %d, шаг 0x%X)",
                tp.name, i, (int)(ent[ENTITY_TYPE] & 7), tp.stride);
            return;
        }
        ++checked;
        maxIndex = i;
    }
    // Ждём, пока в пуле появится сущность не в нулевом слоте — только так проверяется размер элемента.
    if (maxIndex >= 1) {
        tp.state = POOL_OK;
        tp.count = pool->size;
        tp.slots = new Slot[tp.count]();
        Log("[ok] Интерполяция «%s»: пул проверен (%d слотов, проверено %d)", tp.name, tp.count, checked);
    }
}

static GamePool* GetPool(TrackedPool& tp)
{
    GamePool* pool = Mem<GamePool*>(tp.poolPtrAddr);
    if (!pool || !pool->objects || !pool->byteMap || pool->size <= 0) return nullptr;
    if (tp.state == POOL_UNCHECKED) ValidatePool(tp, pool);
    if (tp.state != POOL_OK || pool->size != tp.count) return nullptr;
    return pool;
}

static uint8_t* CameraFrame()
{
    uint8_t* cam = Mem<uint8_t*>(ADDR_RW_CAMERA);
    if (!cam || cam[0] != RW_CAMERA) return nullptr;
    return *(uint8_t**)(cam + RWOBJECT_PARENT);
}

static void CaptureSlot(Slot& s, void* owner, uint8_t* frame, bool toCurr)
{
    if (s.owner != owner || s.frame != frame) {
        s.owner = owner; s.frame = frame;
        s.hasPrev = s.hasCurr = s.isApplied = false;
    }
    if (toCurr) { s.curr = *FrameMatrix(frame); s.hasCurr = true; }
    else        { s.prev = *FrameMatrix(frame); s.hasPrev = true; }
}

static void CaptureAll(bool toCurr)
{
    for (int p = 0; p < POOL_COUNT; ++p) {
        TrackedPool& tp = g_pools[p];
        GamePool* pool = GetPool(tp);
        if (!pool) continue;
        for (int i = 0; i < tp.count; ++i) {
            Slot& s = tp.slots[i];
            uint8_t* ent = pool->objects + (size_t)i * tp.stride;
            uint8_t* frame = (pool->byteMap[i] & 0x80) ? nullptr : EntityFrame(ent, tp.entityType);
            if (!frame) { s.owner = nullptr; s.hasPrev = s.hasCurr = s.isApplied = false; continue; }
            CaptureSlot(s, ent, frame, toCurr);
        }
    }
    if (g_cfg.interpolateCamera) {
        uint8_t* frame = CameraFrame();
        if (frame) CaptureSlot(g_cameraSlot, Mem<void*>(ADDR_RW_CAMERA), frame, toCurr);
        else g_cameraSlot.owner = nullptr;
    }
}

// --- статистика для лога ---
struct Stats {
    DWORD lastLog;
    unsigned frames, steps, passthrough, applied, overwritten, skippedTeleport;
    bool cameraApplied;
};
static Stats g_stats;

static void ApplySlot(Slot& s, float alpha, bool isCamera)
{
    s.isApplied = false;
    if (!s.hasPrev || !s.hasCurr) return;
    if (memcmp(&s.prev, &s.curr, sizeof(RwMatrix)) == 0) return; // не двигался
    if (!InterpolateMatrix(s.prev, s.curr, alpha, s.applied, isCamera)) { ++g_stats.skippedTeleport; return; }
    *FrameMatrix(s.frame) = s.applied;
    RwFrameUpdateObjects(s.frame);
    s.isApplied = true;
    ++g_stats.applied;
    if (isCamera) g_stats.cameraApplied = true;
}

static void ApplyAll(float alpha)
{
    for (int p = 0; p < POOL_COUNT; ++p) {
        TrackedPool& tp = g_pools[p];
        if (tp.state != POOL_OK) continue;
        for (int i = 0; i < tp.count; ++i) ApplySlot(tp.slots[i], alpha, false);
    }
    if (g_cfg.interpolateCamera && g_cameraSlot.owner) ApplySlot(g_cameraSlot, alpha, true);
}

// Вернуть настоящие (физические) матрицы перед следующим шагом логики.
static void RestoreSlot(Slot& s)
{
    if (!s.isApplied) return;
    s.isApplied = false;
    RwMatrix* m = FrameMatrix(s.frame);
    if (memcmp(m, &s.applied, sizeof(RwMatrix)) != 0) { ++g_stats.overwritten; return; } // кто-то уже записал своё
    *m = s.curr;
    RwFrameUpdateObjects(s.frame);
}

static void RestoreAll()
{
    for (int p = 0; p < POOL_COUNT; ++p) {
        TrackedPool& tp = g_pools[p];
        if (tp.state != POOL_OK) continue;
        GamePool* pool = Mem<GamePool*>(tp.poolPtrAddr);
        if (!pool || pool->size != tp.count) continue;
        for (int i = 0; i < tp.count; ++i) {
            Slot& s = tp.slots[i];
            if (!s.isApplied) continue;
            // Сущность могли удалить вне CGame::Process (например, SA-MP) — проверяем, что она та же.
            uint8_t* ent = pool->objects + (size_t)i * tp.stride;
            if ((pool->byteMap[i] & 0x80) || s.owner != ent || EntityFrame(ent, tp.entityType) != s.frame) {
                s.isApplied = false; s.owner = nullptr;
                continue;
            }
            RestoreSlot(s);
        }
    }
    if (g_cameraSlot.isApplied) {
        if (Mem<void*>(ADDR_RW_CAMERA) == g_cameraSlot.owner && CameraFrame() == g_cameraSlot.frame)
            RestoreSlot(g_cameraSlot);
        else
            g_cameraSlot.isApplied = false;
    }
}

static void InvalidateAll()
{
    for (int p = 0; p < POOL_COUNT; ++p)
        for (int i = 0; i < g_pools[p].count; ++i)
            g_pools[p].slots[i].hasPrev = g_pools[p].slots[i].hasCurr = false;
    g_cameraSlot.hasPrev = g_cameraSlot.hasCurr = false;
}

// --- главный перехват ---
static float    g_fixedStep;   // шаг физики в единицах игры (1.0 = 20 мс)
static float    g_accum;
static uint32_t g_physFrame;
static bool     g_physFrameInit;

static void LogStats()
{
    if (!g_cfg.statsLog) return;
    DWORD now = GetTickCount();
    if (!g_stats.lastLog) { g_stats.lastLog = now; return; }
    DWORD dt = now - g_stats.lastLog;
    if (dt < 10000) return;
    float sec = dt / 1000.0f;
    Log("[stat] кадров/с: %.0f, шагов физики/с: %.0f, без фикс. шага: %u, сглажено матриц/кадр: %.1f, "
        "перезаписано игрой: %u, телепортов: %u, камера: %s",
        g_stats.frames / sec, g_stats.steps / sec, g_stats.passthrough,
        g_stats.frames ? (float)g_stats.applied / g_stats.frames : 0.0f,
        g_stats.overwritten, g_stats.skippedTeleport, g_stats.cameraApplied ? "да" : "нет");
    memset(&g_stats, 0, sizeof(g_stats));
    g_stats.lastLog = now;
}

static volatile unsigned g_hookCalls;

static void __cdecl Hook_GameProcess()
{
    ++g_hookCalls;
    ++g_stats.frames;
    RestoreAll();

    float frameStep = Mem<float>(ADDR_TIMESTEP);
    bool passthrough = Mem<int>(ADDR_GAME_STATE) != 9
                    || Mem<uint8_t>(ADDR_USER_PAUSE) || Mem<uint8_t>(ADDR_CODE_PAUSE)
                    || Mem<uint8_t>(ADDR_MENU_ACTIVE)
                    || !(frameStep > 0.0f);
    if (passthrough) {
        // Пауза, меню, загрузка — работаем как оригинал.
        g_accum = 0.0f;
        InvalidateAll();
        ++g_stats.passthrough;
        g_origProcess();
        LogStats();
        return;
    }

    float frameStepNC = Mem<float>(ADDR_TIMESTEP_NONCLIPPED);
    float oldStep     = Mem<float>(ADDR_OLD_TIMESTEP);
    uint32_t realFrameCounter = Mem<uint32_t>(ADDR_FRAME_COUNTER);
    if (!g_physFrameInit) { g_physFrame = realFrameCounter; g_physFrameInit = true; }

    g_accum += frameStep;
    int steps = 0;
    while (g_accum >= g_fixedStep && steps < g_cfg.maxStepsPerFrame) {
        CaptureAll(false);
        Mem<float>(ADDR_TIMESTEP)            = g_fixedStep;
        Mem<float>(ADDR_TIMESTEP_NONCLIPPED) = g_fixedStep;
        Mem<float>(ADDR_OLD_TIMESTEP)        = g_fixedStep;
        Mem<uint32_t>(ADDR_FRAME_COUNTER)    = ++g_physFrame;
        g_origProcess();
        g_accum -= g_fixedStep;
        ++steps;
    }
    if (g_accum >= g_fixedStep) g_accum = fmodf(g_accum, g_fixedStep); // не догоняем бесконечно

    // Для всего, что рисуется после логики (частицы, колёса, HUD), — настоящий шаг кадра.
    Mem<float>(ADDR_TIMESTEP)            = frameStep;
    Mem<float>(ADDR_TIMESTEP_NONCLIPPED) = frameStepNC;
    Mem<float>(ADDR_OLD_TIMESTEP)        = oldStep;
    Mem<uint32_t>(ADDR_FRAME_COUNTER)    = realFrameCounter;

    g_stats.steps += steps;
    if (g_cfg.interpolation) {
        if (steps > 0) CaptureAll(true);
        ApplyAll(g_accum / g_fixedStep);
    }
    LogStats();
}

// Ищем в Idle() инструкцию call CGame::Process и перенаправляем её на наш обработчик.
static bool InstallPhysicsHook()
{
    if (!IsReadable(ADDR_IDLE, ADDR_IDLE_END - ADDR_IDLE + 5)) {
        Log("[!!] Физика: код Idle() недоступен");
        return false;
    }
    int found = 0;
    for (uintptr_t a = ADDR_IDLE; a < ADDR_IDLE_END; ++a) {
        if (Mem<uint8_t>(a) != 0xE8) continue;
        uintptr_t target = a + 5 + Mem<int32_t>(a + 1);
        if (target == ADDR_CGAME_PROCESS) {
            if (!g_callSite) g_callSite = a;
            ++found;
        }
    }
    if (!g_callSite) {
        Log("[!!] Физика: вызов CGame::Process в Idle() не найден. Вызовы из Idle() в чужой код:");
        int listed = 0;
        for (uintptr_t a = ADDR_IDLE; a < ADDR_IDLE_END && listed < 20; ++a) {
            if (Mem<uint8_t>(a) != 0xE8) continue;
            uintptr_t target = a + 5 + Mem<int32_t>(a + 1);
            if (!InGameImage(target)) { Log("      0x%06X -> 0x%08X", (unsigned)a, (unsigned)target); ++listed; }
        }
        return false;
    }
    int32_t rel = (int32_t)((uintptr_t)&Hook_GameProcess - (g_callSite + 5));
    if (!WriteMem<int32_t>(g_callSite + 1, rel)) {
        Log("[!!] Физика: не удалось записать перехват");
        g_callSite = 0;
        return false;
    }
    Log("[ok] Физика: перехват по адресу 0x%06X (найдено вызовов: %d), %d шагов/с, интерполяция: %s",
        (unsigned)g_callSite, found, g_cfg.physicsHz, g_cfg.interpolation ? "вкл" : "выкл");
    return true;
}

static void CheckPhysicsHookAlive()
{
    if (!g_callSite) return;
    uintptr_t target = g_callSite + 5 + Mem<int32_t>(g_callSite + 1);
    if (target != (uintptr_t)&Hook_GameProcess)
        Log("[!!] Физика: наш перехват перезаписан другим модом (теперь вызов идёт в 0x%08X)", (unsigned)target);
    else if (g_hookCalls == 0)
        Log("[!!] Физика: перехват на месте, но игра его не вызывает");
    else
        Log("[ok] Физика: перехват работает");
}

// ============================================================================
// Запуск
// ============================================================================
static DWORD WINAPI WorkerThread(LPVOID)
{
    // Ждём, пока игра загрузится, иначе её собственная инициализация перезапишет настройки.
    while (Mem<int>(ADDR_GAME_STATE) != 9) Sleep(100);

    ApplyFrameDelay();
    ApplyStreamingMemory();
    ApplyFps();
    if (g_cfg.fps > 0) Log("[ok] FPS-лимит: %d", g_cfg.fps);

    Sleep(5000); // даём SA-MP/CRMP поставить свои перехваты
    CheckPhysicsHookAlive();

    if (g_cfg.fps > 0 && g_cfg.forceFps) {
        for (;;) {          // SA-MP/CRMP при подключении к серверу ставят свой лимит — возвращаем наш
            Sleep(1000);
            ApplyFps();
        }
    }
    return 0;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(module);

    GetModuleFileNameA(module, g_iniPath, MAX_PATH);
    char* dot = strrchr(g_iniPath, '.');
    if (dot) *dot = 0;
    snprintf(g_logPath, MAX_PATH, "%s.log", g_iniPath);
    strncat(g_iniPath, ".ini", MAX_PATH - strlen(g_iniPath) - 1);

    DeleteFileA(g_logPath);
    LoadConfig();
    Log("PerfFix %s загружен", PERFFIX_VERSION);

    ApplySystemTweaks();

    if (!IsGtaSa10US()) {
        Log("[!!] Это не gta_sa.exe 1.0 US — патчи игры пропущены (системные настройки применены)");
        return TRUE;
    }

    ApplyStreamingMemory(); // рано — чтобы стартовая загрузка мира уже шла с большим лимитом

    if (g_cfg.physicsEnabled) {
        g_fixedStep = 50.0f / (float)g_cfg.physicsHz;
        InstallPhysicsHook();
    }

    if (HANDLE t = CreateThread(NULL, 0, WorkerThread, NULL, 0, NULL)) CloseHandle(t);
    return TRUE;
}
