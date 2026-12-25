using System;
using System.Collections;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using UnityEngine;
using UnityEngine.InputSystem;
using UnityEngine.InputSystem.LowLevel;
using UnityEngine.Rendering;
using UnityEngine.SceneManagement;
using UnityEngine.UI;

public static class SuperAlloyLocal
{
    [StructLayout(LayoutKind.Sequential)]
    private struct HostPad
    {
        public uint buttons;
        public int connected;
        public float lx, ly, rx, rz, hatX, hatY, lTrig, rTrig;
    }

    [DllImport("superalloy_input", CallingConvention = CallingConvention.Cdecl)]
    private static extern void superalloy_input_snapshot(IntPtr pads);

    private static bool s_initialized;
    private static bool s_loggedRes;

    private static IntPtr s_padBuf;
    private static Gamepad s_virtualPad;
    private static uint s_lastButtons;
    private static float s_lastLx, s_lastLy, s_lastRx, s_lastRz, s_lastLt, s_lastRt;
    private static bool s_sentOnce;
    private static bool s_loggedPad;
    private static bool s_joinedPlayer;

    private static AssetBundle s_storyBundle;
    private static Dictionary<int, string> s_storyPaths;
    private static readonly List<KeyValuePair<int, Sprite>> s_storyLru = new List<KeyValuePair<int, Sprite>>();

    private static AssetBundle s_charaBundle;
    private static Dictionary<int, string> s_charaPaths;
    private static readonly List<KeyValuePair<int, Sprite>> s_charaLru = new List<KeyValuePair<int, Sprite>>();

    private static AssetBundle s_hintBundle;
    private static Dictionary<string, string> s_hintPaths;
    private static readonly List<KeyValuePair<string, Sprite>> s_hintLru = new List<KeyValuePair<string, Sprite>>();

    private static bool LogsEnabled()
    {
        return Environment.GetEnvironmentVariable("UA_KEEP_LOGS") == "1";
    }

    private static void Log(string msg)
    {
        if (LogsEnabled())
            Debug.Log("[SuperAlloyLocal] " + msg);
    }

    public static void Initialize()
    {
        if (s_initialized) return;
        s_initialized = true;
        try
        {
            Debug.unityLogger.logEnabled = LogsEnabled();
            QualitySettings.antiAliasing = 0;
            QualitySettings.shadows = ShadowQuality.Disable;
            QualitySettings.shadowCascades = 0;
            QualitySettings.vSyncCount = 0;
            QualitySettings.anisotropicFiltering = AnisotropicFiltering.Disable;
            QualitySettings.pixelLightCount = 0;
            QualitySettings.softParticles = false;
            QualitySettings.lodBias = 0.75f;
            QualitySettings.particleRaycastBudget = 16;
            QualitySettings.skinWeights = SkinWeights.OneBone;
            QualitySettings.asyncUploadTimeSlice = 4;
            QualitySettings.asyncUploadBufferSize = 8;
            Application.targetFrameRate = 60;
            Time.maximumDeltaTime = 0.05f;
            Time.fixedDeltaTime = 0.02f;
            Physics2D.velocityIterations = 4;
            Physics2D.positionIterations = 2;
            Physics2D.reuseCollisionCallbacks = true;
            EnsureSaveDir();
            s_padBuf = Marshal.AllocHGlobal(Marshal.SizeOf<HostPad>() * 4);
            InputSystem.onBeforeUpdate += PumpInput;
            SceneManager.sceneLoaded += OnSceneLoaded;
            Application.lowMemory += OnLowMemory;
            ConfigureAllCameras();
            OptimizeSceneEffects();
            Log("Initialized! Screen=" + Screen.width + "x" + Screen.height +
                " persistentDataPath=" + Application.persistentDataPath);
        }
        catch (Exception ex)
        {
            Debug.LogError("[SuperAlloyLocal] Initialize error: " + ex);
        }
    }

    private static void PumpInput()
    {
        if (s_padBuf == IntPtr.Zero) return;
        HostPad p;
        try
        {
            superalloy_input_snapshot(s_padBuf);
            p = Marshal.PtrToStructure<HostPad>(s_padBuf);
        }
        catch (Exception ex)
        {
            if (!s_loggedPad)
            {
                s_loggedPad = true;
                Debug.LogWarning("[SuperAlloyLocal] superalloy_input_snapshot failed: " + ex.Message);
            }
            return;
        }

        try
        {
            if (Mouse.current == null)
            {
                var vm = InputSystem.AddDevice<Mouse>("VirtualMouse");
                if (vm != null) vm.MakeCurrent();
            }
            if (Keyboard.current == null)
            {
                var vk = InputSystem.AddDevice<Keyboard>("VirtualKeyboard");
                if (vk != null) vk.MakeCurrent();
            }

            // Remove any non-bridge AndroidGamepad devices so PlayerInput never splits into phantom P2.
            var allPads = Gamepad.all;
            for (int i = allPads.Count - 1; i >= 0; i--)
            {
                if (allPads[i] != s_virtualPad)
                {
                    Log("Removing non-bridge gamepad: " + allPads[i].name + " (" + allPads[i].displayName + ")");
                    InputSystem.RemoveDevice(allPads[i]);
                }
            }

            if (p.connected == 0) return;

            if (s_virtualPad == null)
            {
                s_virtualPad = InputSystem.AddDevice<Gamepad>("Xbox Controller");
                if (s_virtualPad == null) return;
                s_virtualPad.MakeCurrent();
                Log("Registered bridge InputSystem Gamepad: " + s_virtualPad.name + " (" + s_virtualPad.displayName + ")");
            }

            if (!s_joinedPlayer && PlayerInputManager.instance != null && PlayerInput.all.Count == 0)
            {
                try
                {
                    var pi = PlayerInputManager.instance.JoinPlayer(0, -1, null, s_virtualPad);
                    if (pi != null)
                    {
                        s_joinedPlayer = true;
                        Log("Auto-joined PlayerInput P1 on " + s_virtualPad.name);
                    }
                }
                catch (Exception jex)
                {
                    if (!s_loggedPad)
                        Log("JoinPlayer note: " + jex.Message);
                }
            }
            if (!s_loggedPad)
            {
                s_loggedPad = true;
                Log("Pad0 bridge active! PlayerInput.all=" + PlayerInput.all.Count + " Gamepad.current=" + (Gamepad.current != null ? Gamepad.current.name : "null"));
            }

            uint b = p.buttons;
            if (p.hatY < -0.5f) b |= 1u << 12;
            if (p.hatY > 0.5f)  b |= 1u << 13;
            if (p.hatX < -0.5f) b |= 1u << 14;
            if (p.hatX > 0.5f)  b |= 1u << 15;
            if (p.lTrig > 0.5f) b |= 1u << 6;
            if (p.rTrig > 0.5f) b |= 1u << 7;

            float lx = p.lx;
            float ly = -p.ly;
            float rx = p.rx;
            float ry = -p.rz;
            float lt = p.lTrig;
            float rt = p.rTrig;

            if (s_sentOnce && b == s_lastButtons &&
                Mathf.Approximately(lx, s_lastLx) && Mathf.Approximately(ly, s_lastLy) &&
                Mathf.Approximately(rx, s_lastRx) && Mathf.Approximately(ry, s_lastRz) &&
                Mathf.Approximately(lt, s_lastLt) && Mathf.Approximately(rt, s_lastRt))
                return;

            s_sentOnce = true;
            s_lastButtons = b;
            s_lastLx = lx; s_lastLy = ly;
            s_lastRx = rx; s_lastRz = ry;
            s_lastLt = lt; s_lastRt = rt;

            GamepadState state = new GamepadState();
            state = state
                .WithButton(GamepadButton.South,         (b & (1u << 0)) != 0)
                .WithButton(GamepadButton.East,          (b & (1u << 1)) != 0)
                .WithButton(GamepadButton.West,          (b & (1u << 2)) != 0)
                .WithButton(GamepadButton.North,         (b & (1u << 3)) != 0)
                .WithButton(GamepadButton.LeftShoulder,  (b & (1u << 4)) != 0)
                .WithButton(GamepadButton.RightShoulder, (b & (1u << 5)) != 0)
                .WithButton(GamepadButton.LeftTrigger,   (b & (1u << 6)) != 0)
                .WithButton(GamepadButton.RightTrigger,  (b & (1u << 7)) != 0)
                .WithButton(GamepadButton.Start,         (b & (1u << 8)) != 0)
                .WithButton(GamepadButton.Select,        (b & (1u << 9)) != 0)
                .WithButton(GamepadButton.LeftStick,     (b & (1u << 10)) != 0)
                .WithButton(GamepadButton.DpadUp,        (b & (1u << 12)) != 0)
                .WithButton(GamepadButton.DpadDown,      (b & (1u << 13)) != 0)
                .WithButton(GamepadButton.DpadLeft,      (b & (1u << 14)) != 0)
                .WithButton(GamepadButton.DpadRight,     (b & (1u << 15)) != 0);
            state.leftStick = new Vector2(lx, ly);
            state.rightStick = new Vector2(rx, ry);
            state.leftTrigger = lt;
            state.rightTrigger = rt;

            s_virtualPad.MakeCurrent();
            InputSystem.QueueStateEvent(s_virtualPad, state);
        }
        catch (Exception ex)
        {
            if (!s_loggedPad)
            {
                s_loggedPad = true;
                Debug.LogWarning("[SuperAlloyLocal] PumpInput error: " + ex.Message);
            }
        }
    }

    public static void EnsureSaveDir()
    {
        try
        {
            string p = Application.persistentDataPath;
            if (!string.IsNullOrEmpty(p) && !Directory.Exists(p))
                Directory.CreateDirectory(p);
        }
        catch { }
    }

    public static void SafeSetResolution(int width, int height, bool fullscreen)
    {
        if (!s_loggedRes)
        {
            s_loggedRes = true;
            Log("Skipped SetResolution(" + width + "x" + height + ", fs=" + fullscreen +
                ") keeping native " + Screen.width + "x" + Screen.height);
        }
    }

    public static void SafeSetVSync(int count)
    {
        QualitySettings.vSyncCount = 0;
    }

    private static bool FillAspectEnabled()
    {
        string asp = Environment.GetEnvironmentVariable("UA_ASPECT");
        return string.IsNullOrEmpty(asp) || !string.Equals(asp, "16:9", StringComparison.OrdinalIgnoreCase);
    }

    private static void DisablePixelPerfectCrop(Camera cam)
    {
        if (!FillAspectEnabled() || cam == null) return;
        try
        {
            const BindingFlags flags = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;
            Component[] comps = cam.GetComponents<Component>();
            for (int i = 0; i < comps.Length; i++)
            {
                Component c = comps[i];
                if (c == null) continue;
                Type t = c.GetType();
                if (t.Name != "PixelPerfectCamera") continue;
                PropertyInfo px = t.GetProperty("cropFrameX", flags);
                if (px != null && px.CanWrite && px.PropertyType == typeof(bool)) px.SetValue(c, false, null);
                PropertyInfo py = t.GetProperty("cropFrameY", flags);
                if (py != null && py.CanWrite && py.PropertyType == typeof(bool)) py.SetValue(c, false, null);
                PropertyInfo cf = t.GetProperty("cropFrame", flags);
                if (cf != null && cf.CanWrite && cf.PropertyType.IsEnum) cf.SetValue(c, Enum.ToObject(cf.PropertyType, 0), null);
                FieldInfo fx = t.GetField("m_CropFrameX", flags);
                if (fx != null && fx.FieldType == typeof(bool)) fx.SetValue(c, false);
                FieldInfo fy = t.GetField("m_CropFrameY", flags);
                if (fy != null && fy.FieldType == typeof(bool)) fy.SetValue(c, false);
            }
        }
        catch { }
    }

    private static void OptimizeSceneEffects()
    {
        try
        {
            ParticleSystem[] systems = UnityEngine.Object.FindObjectsOfType<ParticleSystem>(true);
            for (int i = 0; i < systems.Length; i++)
            {
                ParticleSystem ps = systems[i];
                if (ps == null) continue;
                ParticleSystem.MainModule main = ps.main;
                if (main.maxParticles > 48)
                    main.maxParticles = 48;
            }
        }
        catch { }
    }

    // ---- Guarded UI / sorting setters (eliminate per-frame RectMask2D mesh rebuilds & dirty flags) ----
    public static void SetRectMaskPaddingIfChanged(RectMask2D mask, Vector4 pad)
    {
        if (mask != null && mask.padding != pad)
            mask.padding = pad;
    }

    public static void SetAnchoredPosIfChanged(RectTransform rt, Vector2 pos)
    {
        if (rt != null && rt.anchoredPosition != pos)
            rt.anchoredPosition = pos;
    }

    public static void SetImageFillIfChanged(Image img, float fill)
    {
        if (img != null && !Mathf.Approximately(img.fillAmount, fill))
            img.fillAmount = fill;
    }

    public static void SetBehaviourEnabledIfChanged(Behaviour b, bool en)
    {
        if (b != null && b.enabled != en)
            b.enabled = en;
    }

    public static void SetGraphicColorIfChanged(Graphic g, Color c)
    {
        if (g != null && g.color != c)
            g.color = c;
    }

    public static bool IsSkillColorUpToDate(Image img, float cost, float sp, Color activeColor, Color holdColor)
    {
        if (img == null) return true;
        return sp >= cost ? img.color == activeColor : img.color == holdColor;
    }

    public static void SetSortingGroupOrderIfChanged(SortingGroup sg, int order)
    {
        if (sg != null && sg.sortingOrder != order)
            sg.sortingOrder = order;
    }

    public static void SetRendererSortOrderIfChanged(Renderer r, int order)
    {
        if (r != null && r.sortingOrder != order)
            r.sortingOrder = order;
    }

    // ---- Title / Menu overdraw elimination (cuts 22 fullscreen layers / 20,964 verts -> 5 layers) ----
    private static int s_titleBgSeq;
    private static readonly List<SpriteRenderer> s_hiddenTitleSprites = new List<SpriteRenderer>();

    private static Transform FindTitleRoot(MonoBehaviour mts)
    {
        if (mts == null) return null;
        Transform t = mts.transform;
        Transform ui = t.Find("UI_TitleInterface");
        if (ui != null) return t;
        if (t.parent != null && t.parent.Find("UI_TitleInterface") != null) return t.parent;
        return t.root;
    }

    public static void OnMainTitleShowUi(MonoBehaviour mts)
    {
        try
        {
            Transform root = FindTitleRoot(mts);
            if (root == null) return;
            Transform ui = root.Find("UI_TitleInterface");
            if (ui == null) return;
            SpriteRenderer[] srs = ui.GetComponentsInChildren<SpriteRenderer>(true);
            int disabled = 0;
            for (int i = 0; i < srs.Length; i++)
            {
                SpriteRenderer sr = srs[i];
                if (sr != null && sr.enabled && sr.color.a <= 0.005f)
                {
                    sr.enabled = false;
                    disabled++;
                }
            }
            if (disabled > 0)
                Log("MainTitleShowUi disabled " + disabled + " invisible afterimage SpriteRenderers");
        }
        catch { }
    }

    public static void OnMainTitleSwitchBg(MonoBehaviour mts, bool show)
    {
        try
        {
            if (mts == null || !mts.isActiveAndEnabled) return;
            int seq = ++s_titleBgSeq;
            Transform root = FindTitleRoot(mts);
            if (root == null) return;
            Transform ui = root.Find("UI_TitleInterface");
            Transform cg = root.Find("CG");
            if (!show)
            {
                for (int i = 0; i < s_hiddenTitleSprites.Count; i++)
                {
                    SpriteRenderer sr = s_hiddenTitleSprites[i];
                    if (sr != null) sr.enabled = true;
                }
                s_hiddenTitleSprites.Clear();
                if (cg != null)
                    mts.StartCoroutine(DisableCgAfterFadeOut(cg, seq));
            }
            else if (ui != null)
            {
                mts.StartCoroutine(HideTitleUnderCgAfterFadeIn(ui, cg, seq));
            }
        }
        catch { }
    }

    private static IEnumerator HideTitleUnderCgAfterFadeIn(Transform ui, Transform cg, int seq)
    {
        yield return new WaitForSecondsRealtime(1.08f);
        if (seq != s_titleBgSeq || ui == null) yield break;
        if (cg != null && !cg.gameObject.activeInHierarchy) yield break;
        s_hiddenTitleSprites.Clear();
        SpriteRenderer[] srs = ui.GetComponentsInChildren<SpriteRenderer>(false);
        for (int i = 0; i < srs.Length; i++)
        {
            SpriteRenderer sr = srs[i];
            if (sr != null && sr.enabled)
            {
                sr.enabled = false;
                s_hiddenTitleSprites.Add(sr);
            }
        }
        Log("MainTitleSwitchBg hid " + s_hiddenTitleSprites.Count + " covered title SpriteRenderers under opaque CG");
    }

    private static IEnumerator DisableCgAfterFadeOut(Transform cg, int seq)
    {
        yield return new WaitForSecondsRealtime(1.08f);
        if (seq != s_titleBgSeq || cg == null) yield break;
        cg.gameObject.SetActive(false);
    }

    public static void OnStageRoomLoaded()
    {
        try
        {
            ConfigureAllCameras();
            OptimizeSceneEffects();
        }
        catch { }
    }

    public static void ConfigureAllCameras()
    {
        try
        {
            Camera[] cams = UnityEngine.Object.FindObjectsOfType<Camera>(true);
            for (int i = 0; i < cams.Length; i++)
            {
                Camera cam = cams[i];
                if (cam == null) continue;
                cam.allowHDR = false;
                cam.allowMSAA = false;
                DisablePixelPerfectCrop(cam);
            }
        }
        catch { }
    }

    private static void OnSceneLoaded(Scene scene, LoadSceneMode mode)
    {
        try
        {
            QualitySettings.vSyncCount = 0;
            ConfigureAllCameras();
            OptimizeSceneEffects();
            Log("SceneLoaded: " + (scene.name ?? "") + " screen=" + Screen.width + "x" + Screen.height);
        }
        catch { }
    }

    private static string ResolveBundlePath(string bundleFileName)
    {
        try
        {
            string dataPath = Application.dataPath;
            if (!string.IsNullOrEmpty(dataPath))
            {
                string dir = Path.GetDirectoryName(dataPath);
                if (!string.IsNullOrEmpty(dir))
                {
                    string p = Path.Combine(dir, "bundles", bundleFileName);
                    if (File.Exists(p)) return p;
                }
            }
        }
        catch { }
        try
        {
            string cwd = Environment.CurrentDirectory;
            if (!string.IsNullOrEmpty(cwd))
            {
                string p = Path.Combine(cwd, "bundles", bundleFileName);
                if (File.Exists(p)) return p;
            }
        }
        catch { }
        return null;
    }

    private static void EnsureIntBundle(string fileName, ref AssetBundle bundle, ref Dictionary<int, string> paths)
    {
        if (paths != null) return;
        paths = new Dictionary<int, string>();
        try
        {
            string p = ResolveBundlePath(fileName);
            if (p == null) { Log("Missing bundle: " + fileName); return; }
            bundle = AssetBundle.LoadFromFile(p);
            if (bundle == null) return;
            string[] names = bundle.GetAllAssetNames();
            for (int i = 0; i < names.Length; i++)
            {
                string fn = Path.GetFileNameWithoutExtension(names[i]);
                int us = fn.IndexOf('_');
                string head = us > 0 ? fn.Substring(0, us) : fn;
                if (int.TryParse(head, out int id))
                    paths[id] = names[i];
            }
            Log("Indexed " + fileName + ": " + paths.Count + " entries (0 textures loaded)");
        }
        catch (Exception ex) { Log("EnsureIntBundle(" + fileName + ") error: " + ex.Message); }
    }

    private static void EnsureHintBundle()
    {
        if (s_hintPaths != null) return;
        s_hintPaths = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        try
        {
            string p = ResolveBundlePath("hintimg.bundle");
            if (p == null) { Log("Missing bundle: hintimg.bundle"); return; }
            s_hintBundle = AssetBundle.LoadFromFile(p);
            if (s_hintBundle == null) return;
            string[] names = s_hintBundle.GetAllAssetNames();
            for (int i = 0; i < names.Length; i++)
            {
                string fn = Path.GetFileNameWithoutExtension(names[i]);
                if (!string.IsNullOrEmpty(fn))
                    s_hintPaths[fn] = names[i];
            }
            Log("Indexed hintimg.bundle: " + s_hintPaths.Count + " entries (0 textures loaded)");
        }
        catch (Exception ex) { Log("EnsureHintBundle error: " + ex.Message); }
    }

    private static void UnloadSprite(Sprite sp)
    {
        if (sp == null) return;
        try
        {
            Texture2D tex = sp.texture;
            Resources.UnloadAsset(sp);
            if (tex != null) Resources.UnloadAsset(tex);
        }
        catch { }
    }

    private static Sprite LoadLru<TKey>(AssetBundle bundle, Dictionary<TKey, string> paths, List<KeyValuePair<TKey, Sprite>> lru, TKey key, int maxKeep)
    {
        for (int i = 0; i < lru.Count; i++)
        {
            if (EqualityComparer<TKey>.Default.Equals(lru[i].Key, key))
            {
                var item = lru[i];
                if (item.Value != null) return item.Value;
                lru.RemoveAt(i);
                break;
            }
        }
        if (bundle == null || paths == null || !paths.TryGetValue(key, out string assetPath))
            return null;
        while (lru.Count >= maxKeep)
        {
            UnloadSprite(lru[0].Value);
            lru.RemoveAt(0);
        }
        Sprite sp = bundle.LoadAsset<Sprite>(assetPath);
        if (sp != null)
        {
            lru.Add(new KeyValuePair<TKey, Sprite>(key, sp));
            Log("On-demand sprite loaded: " + assetPath);
        }
        return sp;
    }

    public static bool HasHintSprite(object unusedDict, string key)
    {
        EnsureHintBundle();
        return key != null && s_hintPaths != null && s_hintPaths.ContainsKey(key);
    }

    public static Sprite GetHintSprite(object unusedDict, string key)
    {
        EnsureHintBundle();
        if (key == null) return null;
        return LoadLru(s_hintBundle, s_hintPaths, s_hintLru, key, 2);
    }

    public static Sprite GetStorySprite(object unusedDict, int id)
    {
        EnsureIntBundle("storyimg.bundle", ref s_storyBundle, ref s_storyPaths);
        return LoadLru(s_storyBundle, s_storyPaths, s_storyLru, id, 2);
    }

    public static bool HasCharaSprite(object unusedDict, int id)
    {
        EnsureIntBundle("charaimg.bundle", ref s_charaBundle, ref s_charaPaths);
        return s_charaPaths != null && s_charaPaths.ContainsKey(id);
    }

    public static Sprite GetCharaSprite(object unusedDict, int id)
    {
        EnsureIntBundle("charaimg.bundle", ref s_charaBundle, ref s_charaPaths);
        return LoadLru(s_charaBundle, s_charaPaths, s_charaLru, id, 2);
    }

    public static void ReleaseLazyAddressables(bool unloadLoaded = false)
    {
        try
        {
            s_storyLru.Clear();
            if (s_storyBundle != null) { s_storyBundle.Unload(unloadLoaded); s_storyBundle = null; }
            s_storyPaths = null;
        }
        catch { s_storyBundle = null; s_storyPaths = null; }
        try
        {
            s_charaLru.Clear();
            if (s_charaBundle != null) { s_charaBundle.Unload(unloadLoaded); s_charaBundle = null; }
            s_charaPaths = null;
        }
        catch { s_charaBundle = null; s_charaPaths = null; }
        try
        {
            s_hintLru.Clear();
            if (s_hintBundle != null) { s_hintBundle.Unload(unloadLoaded); s_hintBundle = null; }
            s_hintPaths = null;
        }
        catch { s_hintBundle = null; s_hintPaths = null; }
    }

    private static bool s_prewarmedItems;
    private static readonly int[] s_commonDropItems = new int[] {
        36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 74, 75, 76, 77
    };

    private static readonly Dictionary<int, string> s_supportPaths = new Dictionary<int, string> {
        { 1,  "Support/1_小薄荷" },
        { 2,  "Support/2_小葡萄" },
        { 3,  "Support/3_兔兔时空速递" },
        { 4,  "Support/4_小狼帽" },
        { 5,  "Support/5_狐狐" },
        { 6,  "Support/6_千千5号" },
        { 7,  "Support/7_琪琪" },
        { 8,  "Support/8_皮皮" },
        { 9,  "Support/9_阿菇菇" },
        { 10, "Support/10_莉恰" },
        { 11, "Support/11_莎莎" },
        { 12, "Support/12_Y-235" },
        { 13, "Support/13_小橘子" },
        { 14, "Support/14_薰衣草" },
        { 15, "Support/15_小琳达" },
        { 16, "Support/16_小雪" },
        { 17, "Support/17_蕾蒂" },
        { 18, "Support/18_绯华" },
        { 19, "Support/19_罗萨琳德" },
        { 20, "Support/20_赤音" },
        { 21, "Support/21_小果果" },
        { 22, "Support/22_小叶子" },
        { 23, "Support/23_莉莉娅" },
        { 24, "Support/24_铃华" },
    };

    public static T GetSupportPrefab<T>(Dictionary<int, T> dict, int id) where T : UnityEngine.Object
    {
        if (dict != null && dict.TryGetValue(id, out T cached) && cached != null)
            return cached;
        if (s_supportPaths.TryGetValue(id, out string path))
        {
            T loaded = Resources.Load<T>(path);
            if (loaded != null)
            {
                if (dict != null) dict[id] = loaded;
                Log("Lazy-loaded Support prefab: " + path);
                return loaded;
            }
        }
        // Fallback if any ID wasn't in the static map
        T[] all = Resources.LoadAll<T>("Support/");
        for (int i = 0; i < all.Length; i++)
        {
            T o = all[i];
            if (o == null) continue;
            string n = o.name;
            int us = n.IndexOf('_');
            if (us > 0 && int.TryParse(n.Substring(0, us), out int oid) && dict != null)
                dict[oid] = o;
        }
        if (dict != null && dict.TryGetValue(id, out T fallback))
            return fallback;
        return null;
    }

    public static void PrewarmCommonItems<T>(Dictionary<int, T> itemDict) where T : UnityEngine.Object
    {
        if (s_prewarmedItems || itemDict == null) return;
        s_prewarmedItems = true;
        try
        {
            int loaded = 0;
            for (int i = 0; i < s_commonDropItems.Length; i++)
            {
                int id = s_commonDropItems[i];
                if (itemDict.ContainsKey(id)) continue;
                T item = Resources.Load<T>("Item/Item_" + id);
                if (item != null)
                {
                    itemDict[id] = item;
                    loaded++;
                }
            }
            Log("Prewarmed " + loaded + " common drop Item prefabs during stage load");
        }
        catch { }
    }

    private static string ReadJsonString(string s, ref int pos, int len, System.Text.StringBuilder sb)
    {
        // Expects s[pos] == '"'
        pos++;
        int start = pos;
        while (pos < len)
        {
            char c = s[pos];
            if (c == '"')
            {
                string plain = s.Substring(start, pos - start);
                pos++;
                return plain;
            }
            if (c == '\\')
                break;
            pos++;
        }
        sb.Length = 0;
        if (pos > start)
            sb.Append(s, start, pos - start);
        while (pos < len)
        {
            char c = s[pos++];
            if (c == '"')
                return sb.ToString();
            if (c == '\\' && pos < len)
            {
                char e = s[pos++];
                switch (e)
                {
                    case '"': sb.Append('"'); break;
                    case '\\': sb.Append('\\'); break;
                    case '/': sb.Append('/'); break;
                    case 'n': sb.Append('\n'); break;
                    case 'r': sb.Append('\r'); break;
                    case 't': sb.Append('\t'); break;
                    case 'b': sb.Append('\b'); break;
                    case 'f': sb.Append('\f'); break;
                    case 'u':
                        if (pos + 4 <= len)
                        {
                            int code = 0;
                            for (int k = 0; k < 4; k++)
                            {
                                char h = s[pos + k];
                                int v = (h >= '0' && h <= '9') ? (h - '0')
                                      : (h >= 'a' && h <= 'f') ? (h - 'a' + 10)
                                      : (h >= 'A' && h <= 'F') ? (h - 'A' + 10) : 0;
                                code = (code << 4) | v;
                            }
                            sb.Append((char)code);
                            pos += 4;
                        }
                        break;
                    default:
                        sb.Append(e);
                        break;
                }
            }
            else
            {
                sb.Append(c);
            }
        }
        return sb.ToString();
    }

    public static void FastLoadLocalization<TLoc>(Dictionary<string, Dictionary<TLoc, string>> dict, TLoc chs, TLoc cht, TLoc jpn, TLoc eng)
    {
        if (dict == null) return;
        float t0 = Time.realtimeSinceStartup;
        dict.Clear();
        TextAsset ta = Resources.Load<TextAsset>("localization");
        if (ta == null) return;
        string s = ta.text;
        try { Resources.UnloadAsset(ta); } catch { }
        if (string.IsNullOrEmpty(s)) return;

        int len = s.Length;
        int pos = 0;
        var sb = new System.Text.StringBuilder(256);
        int rows = 0;

        while (pos < len)
        {
            // Find next '{' object
            while (pos < len && s[pos] != '{') pos++;
            if (pos >= len) break;
            pos++; // skip '{'

            string kVal = null, vChs = null, vCht = null, vJpn = null, vEng = null;
            while (pos < len)
            {
                while (pos < len && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n' || s[pos] == ','))
                    pos++;
                if (pos >= len || s[pos] == '}') { if (pos < len) pos++; break; }
                if (s[pos] != '"') { pos++; continue; }
                string field = ReadJsonString(s, ref pos, len, sb);
                while (pos < len && s[pos] != ':') pos++;
                if (pos < len) pos++;
                while (pos < len && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n')) pos++;
                string val = null;
                if (pos < len && s[pos] == '"')
                {
                    val = ReadJsonString(s, ref pos, len, sb);
                }
                else
                {
                    // null / number / bool literal
                    int vStart = pos;
                    while (pos < len && s[pos] != ',' && s[pos] != '}' && s[pos] != ' ' && s[pos] != '\r' && s[pos] != '\n')
                        pos++;
                    string lit = s.Substring(vStart, pos - vStart);
                    val = string.Equals(lit, "null", StringComparison.Ordinal) ? null : lit;
                }
                if (field == "key") kVal = val;
                else if (field == "chs") vChs = val;
                else if (field == "cht") vCht = val;
                else if (field == "jpn") vJpn = val;
                else if (field == "eng") vEng = val;
            }
            if (kVal != null)
            {
                var row = new Dictionary<TLoc, string>(4);
                row[chs] = vChs;
                row[eng] = vEng;
                row[jpn] = vJpn;
                row[cht] = vCht;
                dict[kVal] = row;
                rows++;
            }
        }
        int ms = (int)((Time.realtimeSinceStartup - t0) * 1000f);
        Log("FastLoadLocalization parsed " + rows + " rows in " + ms + " ms");
    }

    private sealed class FastJsonParser
    {
        private readonly string _s;
        private readonly int _len;
        private int _pos;
        private readonly System.Text.StringBuilder _sb = new System.Text.StringBuilder(256);
        private static readonly Dictionary<Type, Dictionary<string, FieldInfo>> s_fieldCache = new Dictionary<Type, Dictionary<string, FieldInfo>>();
        private static readonly Dictionary<Type, Type> s_listElemCache = new Dictionary<Type, Type>();

        public FastJsonParser(string s)
        {
            _s = s ?? "";
            _len = _s.Length;
            _pos = (_len > 0 && _s[0] == '\uFEFF') ? 1 : 0;
        }

        private void SkipWs()
        {
            while (_pos < _len)
            {
                char c = _s[_pos];
                if (c == ' ' || c == '\t' || c == '\r' || c == '\n') _pos++;
                else break;
            }
        }

        private static Dictionary<string, FieldInfo> GetFields(Type t)
        {
            if (s_fieldCache.TryGetValue(t, out var map)) return map;
            map = new Dictionary<string, FieldInfo>(StringComparer.Ordinal);
            for (Type cur = t; cur != null && cur != typeof(object); cur = cur.BaseType)
            {
                FieldInfo[] fs = cur.GetFields(BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly);
                for (int i = 0; i < fs.Length; i++)
                {
                    if (!map.ContainsKey(fs[i].Name))
                        map[fs[i].Name] = fs[i];
                }
            }
            s_fieldCache[t] = map;
            return map;
        }

        private static Type GetListElem(Type t)
        {
            if (s_listElemCache.TryGetValue(t, out var elem)) return elem;
            if (t.IsGenericType && t.GetGenericTypeDefinition() == typeof(List<>))
                elem = t.GetGenericArguments()[0];
            else
                elem = null;
            s_listElemCache[t] = elem;
            return elem;
        }

        private string ReadToken()
        {
            int start = _pos;
            while (_pos < _len)
            {
                char c = _s[_pos];
                if (c == ',' || c == '}' || c == ']' || c == ' ' || c == '\t' || c == '\r' || c == '\n') break;
                _pos++;
            }
            return _s.Substring(start, _pos - start);
        }

        private void SkipValue()
        {
            SkipWs();
            if (_pos >= _len) return;
            char c = _s[_pos];
            if (c == '"') { ReadJsonString(_s, ref _pos, _len, _sb); return; }
            if (c == '{')
            {
                _pos++;
                while (_pos < _len)
                {
                    SkipWs();
                    if (_pos < _len && _s[_pos] == '}') { _pos++; return; }
                    if (_pos < _len && _s[_pos] == '"') ReadJsonString(_s, ref _pos, _len, _sb);
                    SkipWs();
                    if (_pos < _len && _s[_pos] == ':') _pos++;
                    SkipValue();
                    SkipWs();
                    if (_pos < _len && _s[_pos] == ',') _pos++;
                }
                return;
            }
            if (c == '[')
            {
                _pos++;
                while (_pos < _len)
                {
                    SkipWs();
                    if (_pos < _len && _s[_pos] == ']') { _pos++; return; }
                    SkipValue();
                    SkipWs();
                    if (_pos < _len && _s[_pos] == ',') _pos++;
                }
                return;
            }
            ReadToken();
        }

        private int ParseInt()
        {
            int sign = 1;
            if (_pos < _len && _s[_pos] == '-') { sign = -1; _pos++; }
            int v = 0;
            while (_pos < _len)
            {
                char c = _s[_pos];
                if (c >= '0' && c <= '9') { v = v * 10 + (c - '0'); _pos++; }
                else break;
            }
            // If decimal/exp present, skip fractional part
            if (_pos < _len && (_s[_pos] == '.' || _s[_pos] == 'e' || _s[_pos] == 'E'))
                ReadToken();
            return sign * v;
        }

        public object ReadValue(Type targetType)
        {
            SkipWs();
            if (_pos >= _len) return null;
            char c = _s[_pos];
            if (c == 'n' && _pos + 4 <= _len && _s[_pos + 1] == 'u' && _s[_pos + 2] == 'l' && _s[_pos + 3] == 'l')
            {
                _pos += 4;
                return null;
            }
            if (targetType == typeof(string))
            {
                if (c == '"') return ReadJsonString(_s, ref _pos, _len, _sb);
                return ReadToken();
            }
            if (targetType == typeof(int))
            {
                if (c == '"') { string st = ReadJsonString(_s, ref _pos, _len, _sb); int.TryParse(st, out int iv); return iv; }
                return ParseInt();
            }
            if (targetType == typeof(long))
            {
                string tok = (c == '"') ? ReadJsonString(_s, ref _pos, _len, _sb) : ReadToken();
                long.TryParse(tok, System.Globalization.NumberStyles.Integer, System.Globalization.CultureInfo.InvariantCulture, out long lv);
                return lv;
            }
            if (targetType == typeof(float))
            {
                string tok = (c == '"') ? ReadJsonString(_s, ref _pos, _len, _sb) : ReadToken();
                float.TryParse(tok, System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out float fv);
                return fv;
            }
            if (targetType == typeof(double))
            {
                string tok = (c == '"') ? ReadJsonString(_s, ref _pos, _len, _sb) : ReadToken();
                double.TryParse(tok, System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out double dv);
                return dv;
            }
            if (targetType == typeof(bool))
            {
                if (c == 't') { _pos += 4; return true; }
                if (c == 'f') { _pos += 5; return false; }
                return ParseInt() != 0;
            }
            if (targetType.IsEnum)
            {
                if (c == '"')
                {
                    string en = ReadJsonString(_s, ref _pos, _len, _sb);
                    return Enum.Parse(targetType, en, true);
                }
                return Enum.ToObject(targetType, ParseInt());
            }
            Type listElem = GetListElem(targetType);
            if (listElem != null)
            {
                IList list = (IList)Activator.CreateInstance(targetType);
                if (c != '[') { SkipValue(); return list; }
                _pos++;
                while (_pos < _len)
                {
                    SkipWs();
                    if (_pos < _len && _s[_pos] == ']') { _pos++; break; }
                    list.Add(ReadValue(listElem));
                    SkipWs();
                    if (_pos < _len && _s[_pos] == ',') _pos++;
                }
                return list;
            }
            if (c == '{')
            {
                object obj = Activator.CreateInstance(targetType);
                Dictionary<string, FieldInfo> fields = GetFields(targetType);
                _pos++;
                while (_pos < _len)
                {
                    SkipWs();
                    if (_pos < _len && _s[_pos] == '}') { _pos++; break; }
                    if (_pos >= _len || _s[_pos] != '"') { _pos++; continue; }
                    string name = ReadJsonString(_s, ref _pos, _len, _sb);
                    SkipWs();
                    if (_pos < _len && _s[_pos] == ':') _pos++;
                    if (fields.TryGetValue(name, out FieldInfo fi))
                    {
                        object val = ReadValue(fi.FieldType);
                        if (val != null || !fi.FieldType.IsValueType)
                            fi.SetValue(obj, val);
                    }
                    else
                    {
                        SkipValue();
                    }
                    SkipWs();
                    if (_pos < _len && _s[_pos] == ',') _pos++;
                }
                return obj;
            }
            SkipValue();
            return null;
        }
    }

    public static T FastDeserializeJson<T>(string json)
    {
        float t0 = Time.realtimeSinceStartup;
        var p = new FastJsonParser(json);
        T obj = (T)p.ReadValue(typeof(T));
        int ms = (int)((Time.realtimeSinceStartup - t0) * 1000f);
        Log("FastDeserializeJson<" + typeof(T).Name + "> (" + (json != null ? json.Length : 0) + " chars) in " + ms + " ms");
        return obj;
    }

    public static void OnSplashOpen(Component splash, bool forceTap, bool hasSaveFile)
    {
        try
        {
            if (splash == null || forceTap || !hasSaveFile) return;
            Component anim = splash.GetComponent("Animator");
            if (anim != null)
            {
                PropertyInfo sp = anim.GetType().GetProperty("speed", BindingFlags.Instance | BindingFlags.Public);
                if (sp != null && sp.CanWrite)
                    sp.SetValue(anim, 3.0f, null);
            }
        }
        catch { }
    }

    public static void PostBootGC()
    {
        try
        {
            GC.Collect();
        }
        catch { }
    }

    public static void OnStageTransition()
    {
        try
        {
            ConfigureAllCameras();
            OptimizeSceneEffects();
            ReleaseLazyAddressables(false);
            Resources.UnloadUnusedAssets();
            GC.Collect();
        }
        catch { }
    }

    private static void OnLowMemory()
    {
        try
        {
            ReleaseLazyAddressables(true);
            Resources.UnloadUnusedAssets();
            GC.Collect();
        }
        catch { }
    }
}
