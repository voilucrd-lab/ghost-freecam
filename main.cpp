// Ghost Freecam - mod native cho LeviLauncher (Android, arm64-v8a).
//
// Nut ma tren man hinh (kieu bat/tat). Bat: vao che do spectator (bay xuyen vat the).
// Tat: ve lai che do choi ban dau. Viec doi che do duoc lam bang lenh chat
// (/gamemode ...), nen can bat cheat / co quyen operator.
//
// Khong hook bo nho game => khong phu thuoc offset tung phien ban Minecraft.

#include <jni.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

#include <pl/Mod.hpp>
#include <pl/ModMenu.hpp>

namespace ghost_freecam {
namespace {

constexpr int kKeyT = 48;     // AKEYCODE_T     (mo chat)
constexpr int kKeyEnter = 66; // AKEYCODE_ENTER (gui chat)
constexpr int kActionDown = 0;
constexpr int kActionUp = 1;

constexpr int kKeyHoldMs = 40;
constexpr int kOpenChatDelayMs = 400;
constexpr int kTypeDelayMs = 200;

constexpr const char *kActivityClassJni = "com/mojang/minecraftpe/MainActivity";
constexpr const char *kActivityClassName = "com.mojang.minecraftpe.MainActivity";

constexpr const char *kModuleId = "ghost_freecam";
constexpr const char *kButtonId = "ghost_freecam_toggle";
constexpr const char *kCfgExitMode = "exit_mode";

// Icon con ma (trang, mat den).
const char *const kGhostSvg =
    "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 24 24\">"
    "<path fill=\"#FFFFFF\" d=\"M4 11A8 8 0 0 1 20 11L20 21L17.33 19L14.67 21L12 19L9.33 21L6.67 19L4 21Z\"/>"
    "<circle cx=\"9\" cy=\"11\" r=\"1.7\" fill=\"#1E1E1F\"/>"
    "<circle cx=\"15\" cy=\"11\" r=\"1.7\" fill=\"#1E1E1F\"/>"
    "</svg>";

pl::log::Logger &log() { return pl::log::Logger::getOrCreate("GhostFreecam"); }

bool clearPending(JNIEnv *env) {
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return true;
    }
    return false;
}

// Android jni.h: AttachCurrentThread(JNIEnv**, void*). Mot so jni.h khac: (void**, void*).
// Hai overload nay chon dung dang ma header dang dung.
template <typename Vm, typename E>
auto attachThread(Vm *vm, E **env, void *args, int) -> decltype(vm->AttachCurrentThread(env, args)) {
    return vm->AttachCurrentThread(env, args);
}
template <typename Vm, typename E>
auto attachThread(Vm *vm, E **env, void *args, long) {
    return vm->AttachCurrentThread(reinterpret_cast<void **>(env), args);
}

// Gui lenh chat vao game: bam T -> dat chu vao o chat -> bam Enter.
// Chi goi ham public/JNI cua com.mojang.minecraftpe.MainActivity.
class GameBridge {
  public:
    static GameBridge &get() {
        static GameBridge bridge;
        return bridge;
    }

    void init(JavaVM *vm) {
        mVm = vm;
        std::lock_guard<std::mutex> lock(mMutex);
        mStop = false;
    }

    void shutdown() {
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mStop = true;
            mQueue.clear();
        }
        mCv.notify_all();
        if (mWorker.joinable()) {
            mWorker.join();
        }
    }

    // Goi tu thread Java (callback nut bam cua launcher). Tra ve ngay.
    void send(const std::string &command) {
        if (!mVm) {
            log().error("JavaVM chua san sang");
            return;
        }
        JNIEnv *env = nullptr;
        bool attached = false;
        jint rc = mVm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6);
        if (rc == JNI_EDETACHED) {
            if (attachThread(mVm, &env, nullptr, 0) != JNI_OK) {
                log().error("Khong attach duoc thread vao JVM");
                return;
            }
            attached = true;
        } else if (rc != JNI_OK || env == nullptr) {
            log().error("GetEnv that bai: {}", static_cast<int>(rc));
            return;
        }

        const bool ok = resolve(env);
        if (attached) {
            mVm->DetachCurrentThread();
        }
        if (!ok) {
            log().error("Khong tim thay MainActivity (chat command bi bo qua): {}", command);
            return;
        }

        {
            std::lock_guard<std::mutex> lock(mMutex);
            if (mStop) {
                return;
            }
            mQueue.push_back(command);
            if (!mWorker.joinable()) {
                mWorker = std::thread([this] { run(); });
            }
        }
        mCv.notify_one();
    }

  private:
    GameBridge() = default;

    // Tim class + method 1 lan. Phai goi tu thread Java de FindClass dung class loader cua app.
    bool resolve(JNIEnv *env) {
        std::lock_guard<std::mutex> lock(mResolveMutex);
        if (mActivityCls && mMidKey && mMidText && mFidInstance) {
            return true;
        }

        jclass local = env->FindClass(kActivityClassJni);
        if (local == nullptr || clearPending(env)) {
            local = loadViaApplicationLoader(env);
        }
        if (local == nullptr) {
            return false;
        }

        jclass global = static_cast<jclass>(env->NewGlobalRef(local));
        env->DeleteLocalRef(local);
        if (global == nullptr) {
            return false;
        }

        jmethodID key = env->GetMethodID(global, "nativeKeyHandler", "(II)Z");
        clearPending(env);
        jmethodID text = env->GetMethodID(global, "nativeSetTextboxText", "(Ljava/lang/String;II)V");
        clearPending(env);
        jfieldID inst = env->GetStaticFieldID(global, "mInstance", "Lcom/mojang/minecraftpe/MainActivity;");
        clearPending(env);

        if (key == nullptr || text == nullptr || inst == nullptr) {
            log().error("MainActivity thieu nativeKeyHandler/nativeSetTextboxText/mInstance");
            env->DeleteGlobalRef(global);
            return false;
        }

        mActivityCls = global;
        mMidKey = key;
        mMidText = text;
        mFidInstance = inst;
        log().info("Da tim thay MainActivity");
        return true;
    }

    // Du phong: lay class loader cua Application (khi FindClass khong thay).
    static jclass loadViaApplicationLoader(JNIEnv *env) {
        jclass activityThread = env->FindClass("android/app/ActivityThread");
        if (activityThread == nullptr || clearPending(env)) {
            return nullptr;
        }
        jmethodID currentApp =
            env->GetStaticMethodID(activityThread, "currentApplication", "()Landroid/app/Application;");
        if (currentApp == nullptr || clearPending(env)) {
            return nullptr;
        }
        jobject app = env->CallStaticObjectMethod(activityThread, currentApp);
        if (app == nullptr || clearPending(env)) {
            return nullptr;
        }
        jclass appCls = env->GetObjectClass(app);
        jmethodID getLoader = env->GetMethodID(appCls, "getClassLoader", "()Ljava/lang/ClassLoader;");
        if (getLoader == nullptr || clearPending(env)) {
            return nullptr;
        }
        jobject loader = env->CallObjectMethod(app, getLoader);
        if (loader == nullptr || clearPending(env)) {
            return nullptr;
        }
        jclass loaderCls = env->FindClass("java/lang/ClassLoader");
        jmethodID loadClass =
            env->GetMethodID(loaderCls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        if (loadClass == nullptr || clearPending(env)) {
            return nullptr;
        }
        jstring name = env->NewStringUTF(kActivityClassName);
        jobject cls = env->CallObjectMethod(loader, loadClass, name);
        env->DeleteLocalRef(name);
        if (cls == nullptr || clearPending(env)) {
            return nullptr;
        }
        return static_cast<jclass>(cls);
    }

    // Cho (co the bi ngat khi shutdown). Tra ve false neu dang dung.
    bool sleepMs(int ms) {
        std::unique_lock<std::mutex> lock(mMutex);
        return !mCv.wait_for(lock, std::chrono::milliseconds(ms), [this] { return mStop; });
    }

    void tapKey(JNIEnv *env, jobject activity, int keyCode) {
        env->CallBooleanMethod(activity, mMidKey, static_cast<jint>(keyCode), static_cast<jint>(kActionDown));
        clearPending(env);
        sleepMs(kKeyHoldMs);
        env->CallBooleanMethod(activity, mMidKey, static_cast<jint>(keyCode), static_cast<jint>(kActionUp));
        clearPending(env);
    }

    void typeCommand(JNIEnv *env, const std::string &command) {
        jobject activity = env->GetStaticObjectField(mActivityCls, mFidInstance);
        if (clearPending(env) || activity == nullptr) {
            log().error("MainActivity.mInstance dang null (game chua san sang?)");
            return;
        }

        tapKey(env, activity, kKeyT);
        if (!sleepMs(kOpenChatDelayMs)) {
            env->DeleteLocalRef(activity);
            return;
        }

        jstring text = env->NewStringUTF(command.c_str());
        const jint len = static_cast<jint>(command.size()); // lenh chi co ky tu ASCII
        env->CallVoidMethod(activity, mMidText, text, len, len);
        clearPending(env);
        env->DeleteLocalRef(text);

        if (sleepMs(kTypeDelayMs)) {
            tapKey(env, activity, kKeyEnter);
        }
        env->DeleteLocalRef(activity);
        log().info("Da gui lenh: {}", command);
    }

    void run() {
        JNIEnv *env = nullptr;
        char threadName[] = "ghost-freecam";
        JavaVMAttachArgs args{};
        args.version = JNI_VERSION_1_6;
        args.name = threadName;
        args.group = nullptr;
        if (attachThread(mVm, &env, &args, 0) != JNI_OK || env == nullptr) {
            log().error("Worker khong attach duoc vao JVM");
            return;
        }

        for (;;) {
            std::string command;
            {
                std::unique_lock<std::mutex> lock(mMutex);
                mCv.wait(lock, [this] { return mStop || !mQueue.empty(); });
                if (mStop) {
                    break;
                }
                command = std::move(mQueue.front());
                mQueue.pop_front();
            }
            typeCommand(env, command);
            sleepMs(150); // nghi chut giua 2 lenh
        }

        mVm->DetachCurrentThread();
    }

    JavaVM *mVm = nullptr;

    std::mutex mResolveMutex;
    jclass mActivityCls = nullptr;
    jmethodID mMidKey = nullptr;
    jmethodID mMidText = nullptr;
    jfieldID mFidInstance = nullptr;

    std::mutex mMutex;
    std::condition_variable mCv;
    std::deque<std::string> mQueue;
    std::thread mWorker;
    bool mStop = false;
};

} // namespace

class GhostMod {
  public:
    static GhostMod &instance() {
        static GhostMod mod;
        return mod;
    }

    GhostMod() : mSelf(*ll::mod::NativeMod::current()) {}

    [[nodiscard]] ll::mod::NativeMod &getSelf() const { return mSelf; }

    bool load() {
        GameBridge::get().init(mSelf.getJavaVM());
        return true;
    }

    bool enable() {
        namespace mm = pl::modmenu;

        const bool moduleOk =
            mm::ModuleBuilder(kModuleId, "Ghost Freecam")
                .description("Nút ma: bấm để bay lượn như spectator, bấm lại để về bình thường. "
                             "Cần bật cheat / quyền operator.")
                .defaultEnabled(true)
                .onToggle([this](std::string_view, bool enabled) {
                    if (!enabled) {
                        leaveGhost();
                    }
                })
                .config(kCfgExitMode, "Chế độ khi thoát (0=mặc định thế giới, 1=survival, 2=creative, 3=adventure)",
                        mm::ConfigType::SliderInt, "0", "0", "3")
                .onConfigChanged([this](std::string_view, std::string_view key, std::string_view value) {
                    if (key == kCfgExitMode) {
                        mExitMode = parseExitMode(value);
                    }
                })
                .registerModule();
        if (!moduleOk) {
            log().error("Dang ky module that bai");
            return false;
        }

        const bool buttonOk =
            mm::ButtonBuilder(kButtonId, "Ghost Freecam")
                .moduleId(kModuleId)
                .label("Ma")
                .behavior(mm::ButtonBehavior::Toggle)
                .defaultVisible(true)
                .stylePreset(mm::ButtonStylePreset::Keycap)
                .styleColors(0xCC6B6B6B, 0xCC3C8527, 0xFF1E1E1F)
                .sizeScale(1.0f, 1.0f)
                .svgIcon(kGhostSvg)
                .onEvent([this](std::string_view, mm::ButtonEvent event, float value) {
                    if (event == mm::ButtonEvent::StateChanged) {
                        setGhost(value > 0.5f);
                    }
                })
                .registerButton();
        if (!buttonOk) {
            log().error("Dang ky nut that bai");
            return false;
        }

        log().info("Ghost Freecam da bat");
        return true;
    }

    bool disable() {
        mGhost = false; // game dang dong, khong gui lenh
        pl::modmenu::unregisterButton(kButtonId);
        pl::modmenu::unregisterModule(kModuleId);
        return true;
    }

    bool unload() {
        GameBridge::get().shutdown();
        return true;
    }

  private:
    static int parseExitMode(std::string_view value) {
        if (value.size() == 1 && value[0] >= '0' && value[0] <= '3') {
            return value[0] - '0';
        }
        return 0;
    }

    const char *exitCommand() const {
        switch (mExitMode.load()) {
        case 1:
            return "/gamemode survival";
        case 2:
            return "/gamemode creative";
        case 3:
            return "/gamemode adventure";
        default:
            return "/gamemode default";
        }
    }

    void setGhost(bool on) {
        if (mGhost.exchange(on) == on) {
            return;
        }
        GameBridge::get().send(on ? "/gamemode spectator" : exitCommand());
    }

    void leaveGhost() {
        if (mGhost) {
            setGhost(false);
        }
    }

    ll::mod::NativeMod &mSelf;
    std::atomic<bool> mGhost{false};
    std::atomic<int> mExitMode{0};
};

} // namespace ghost_freecam

PL_REGISTER_MOD(ghost_freecam::GhostMod, ghost_freecam::GhostMod::instance());
