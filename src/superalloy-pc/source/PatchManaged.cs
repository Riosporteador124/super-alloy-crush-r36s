using System;
using System.IO;
using System.Linq;
using Mono.Cecil;
using Mono.Cecil.Cil;

if (args.Length != 3)
    throw new ArgumentException("Usage: PatchManaged <input-Assembly-CSharp.dll> <SuperAlloyLocal.dll> <output-Assembly-CSharp.dll>");

using var resolver = new DefaultAssemblyResolver();
resolver.AddSearchDirectory(Path.GetDirectoryName(Path.GetFullPath(args[0]))!);
resolver.AddSearchDirectory(Path.GetDirectoryName(Path.GetFullPath(args[1]))!);
using var game = ModuleDefinition.ReadModule(args[0], new ReaderParameters { AssemblyResolver = resolver });
using var helper = ModuleDefinition.ReadModule(args[1]);
var localType = helper.Types.Single(t => t.Name == "SuperAlloyLocal");

TypeDefinition TypeDef(string fullName)
{
    var m = game.GetTypes().SingleOrDefault(t => t.FullName == fullName);
    return m ?? throw new InvalidOperationException($"Type not found: {fullName}");
}

MethodDefinition Method(string typeName, string methodName)
{
    var m = TypeDef(typeName).Methods.SingleOrDefault(x => x.Name == methodName);
    return m ?? throw new InvalidOperationException($"Method not found: {typeName}.{methodName}");
}

MethodReference Local(string name) =>
    game.ImportReference(localType.Methods.Single(m => m.Name == name));

bool CallsLocal(MethodDefinition m, string helperName) =>
    m.Body.Instructions.Any(i => i.Operand is MethodReference mr && mr.DeclaringType.Name == "SuperAlloyLocal" && mr.Name == helperName);

void MakeVoidNoop(string typeName, string methodName)
{
    var m = Method(typeName, methodName);
    m.Body = new MethodBody(m);
    m.Body.GetILProcessor().Emit(OpCodes.Ret);
}

void MakeBoolReturn(string typeName, string methodName, bool val)
{
    var m = Method(typeName, methodName);
    m.Body = new MethodBody(m);
    var il = m.Body.GetILProcessor();
    il.Emit(val ? OpCodes.Ldc_I4_1 : OpCodes.Ldc_I4_0);
    il.Emit(OpCodes.Ret);
}

// 1. Neutralize Steamworks completely (offline standalone; SteamManager.Initialized == false)
foreach (var mn in new[] { "Awake", "OnEnable", "OnDestroy", "Update" })
    MakeVoidNoop("SteamManager", mn);
MakeBoolReturn("SteamManager", "get_Initialized", false);
MakeVoidNoop("RoomManager", "IsHaveDLC");
foreach (var mn in new[] { "RefreshLobbyList", "CreateLobby", "JoinLobby", "OpenInviteOverlay", "InviteFriendToCurrentLobby" })
    MakeVoidNoop("SteamOnlineManager", mn);

// 2. Initialize console profile early in SaveLoadManager.Awake and RoomManager.Start
foreach (var (tn, mn) in new[] { ("SaveLoadManager", "Awake"), ("RoomManager", "Start") })
{
    var m = Method(tn, mn);
    if (!CallsLocal(m, "Initialize"))
        m.Body.GetILProcessor().InsertBefore(m.Body.Instructions[0], Instruction.Create(OpCodes.Call, Local("Initialize")));
}

// 3. SaveLoadManager.SetResolution: skip Screen.SetResolution(int,int,bool) while preserving <SetResolution>b__0 UI scaling!
{
    var slm = TypeDef("SaveLoadManager");
    var setRes = slm.Methods.Single(m => m.Name == "SetResolution");
    int replaced = 0;
    foreach (var ins in setRes.Body.Instructions)
    {
        if (ins.OpCode == OpCodes.Call && ins.Operand is MethodReference mr &&
            mr.DeclaringType.FullName == "UnityEngine.Screen" && mr.Name == "SetResolution" &&
            mr.Parameters.Count == 3)
        {
            ins.Operand = Local("SafeSetResolution");
            replaced++;
        }
    }
    if (replaced < 1 && !CallsLocal(setRes, "SafeSetResolution"))
        throw new InvalidOperationException("Expected Screen.SetResolution in SaveLoadManager.SetResolution");
}

// 4. SaveLoadManager.RefreshVsync: force QualitySettings.vSyncCount = 0 (host paces frames cleanly)
{
    var rv = Method("SaveLoadManager", "RefreshVsync");
    int replaced = 0;
    foreach (var ins in rv.Body.Instructions)
    {
        if (ins.OpCode == OpCodes.Call && ins.Operand is MethodReference mr &&
            mr.DeclaringType.FullName == "UnityEngine.QualitySettings" && mr.Name == "set_vSyncCount")
        {
            ins.Operand = Local("SafeSetVSync");
            replaced++;
        }
    }
    if (replaced < 1 && !CallsLocal(rv, "SafeSetVSync"))
        throw new InvalidOperationException("Expected QualitySettings.set_vSyncCount in SaveLoadManager.RefreshVsync");
}

// 5. RoomManager.StartGame: trigger camera cleanup + release lazy Addressables + Resources.UnloadUnusedAssets() on stage change
{
    var sg = Method("RoomManager", "StartGame");
    if (!CallsLocal(sg, "OnStageTransition"))
        sg.Body.GetILProcessor().InsertBefore(sg.Body.Instructions[0], Instruction.Create(OpCodes.Call, Local("OnStageTransition")));
}

// 6. Prevent 918 MB OOM at boot & during gameplay:
foreach (var mn in new[] { "InitStoryImg", "InitCharaImg", "InitHintImg", "InitVideo" })
    MakeVoidNoop("GameDataAsset", mn);

foreach (var mn in new[] { "GetSkillVideo", "get_Id2StoryImg", "get_Id2CharaImg", "get_Id2HintImg" })
{
    var m = Method("GameDataAsset", mn);
    m.Body = new MethodBody(m);
    var il = m.Body.GetILProcessor();
    il.Emit(OpCodes.Ldnull);
    il.Emit(OpCodes.Ret);
}

void RedirectDictLookup(string typeName, string methodName, string dictTypePart, string getItemHelper, string containsHelper)
{
    var m = Method(typeName, methodName);
    int count = 0;
    foreach (var ins in m.Body.Instructions)
    {
        if (ins.OpCode == OpCodes.Callvirt && ins.Operand is MethodReference mr &&
            mr.DeclaringType.FullName.Contains(dictTypePart))
        {
            if (mr.Name == "get_Item")
            {
                ins.OpCode = OpCodes.Call;
                ins.Operand = Local(getItemHelper);
                count++;
            }
            else if (containsHelper != null && mr.Name == "ContainsKey")
            {
                ins.OpCode = OpCodes.Call;
                ins.Operand = Local(containsHelper);
                count++;
            }
        }
    }
    if (count < 1 && !CallsLocal(m, getItemHelper) && (containsHelper == null || !CallsLocal(m, containsHelper)))
        throw new InvalidOperationException($"Expected {dictTypePart} lookup in {typeName}.{methodName}");
}

RedirectDictLookup("UIHintImage", "Open", "Dictionary`2<System.String,UnityEngine.Sprite>", "GetHintSprite", null);
RedirectDictLookup("UiTutorial", "Open", "Dictionary`2<System.String,UnityEngine.Sprite>", "GetHintSprite", "HasHintSprite");
RedirectDictLookup("UiStory", "PlayClip", "Dictionary`2<System.Int32,UnityEngine.Sprite>", "GetStorySprite", null);
RedirectDictLookup("UILibrary", "RefreshChara", "Dictionary`2<System.Int32,UnityEngine.Sprite>", "GetCharaSprite", "HasCharaSprite");
RedirectDictLookup("UILibrary", "UpdateChara", "Dictionary`2<System.Int32,UnityEngine.Sprite>", "GetCharaSprite", "HasCharaSprite");

// 7. Trigger post-boot GC right after SaveLoadManager.LoadSettingFile finishes parsing startup JSON
{
    var lsf = Method("SaveLoadManager", "LoadSettingFile");
    if (!CallsLocal(lsf, "PostBootGC"))
    {
        var il = lsf.Body.GetILProcessor();
        var last = lsf.Body.Instructions.Last();
        il.InsertBefore(last, Instruction.Create(OpCodes.Call, Local("PostBootGC")));
    }
}

// 8. Eliminate virtual gamepad rumble DeviceCommand overhead (4.5% of UnityMain per frame)
MakeVoidNoop("RoomManager", "Vibrate");

// 9. Eliminate Title / Menu overdraw (22 overlapping fullscreen layers / 20,964 verts -> 5 layers)
{
    var showUi = Method("MainTitleScene", "AniM_ShowUi");
    if (!CallsLocal(showUi, "OnMainTitleShowUi"))
    {
        var il = showUi.Body.GetILProcessor();
        foreach (var ret in showUi.Body.Instructions.Where(i => i.OpCode == OpCodes.Ret).ToList())
        {
            il.InsertBefore(ret, Instruction.Create(OpCodes.Ldarg_0));
            il.InsertBefore(ret, Instruction.Create(OpCodes.Call, Local("OnMainTitleShowUi")));
        }
    }

    var switchBg = Method("MainTitleScene", "SwitchBg");
    if (!CallsLocal(switchBg, "OnMainTitleSwitchBg"))
    {
        var swIl = switchBg.Body.GetILProcessor();
        foreach (var ret in switchBg.Body.Instructions.Where(i => i.OpCode == OpCodes.Ret).ToList())
        {
            swIl.InsertBefore(ret, Instruction.Create(OpCodes.Ldarg_0));
            swIl.InsertBefore(ret, Instruction.Create(OpCodes.Ldarg_1));
            swIl.InsertBefore(ret, Instruction.Create(OpCodes.Call, Local("OnMainTitleSwitchBg")));
        }
    }
}

// 10. Eliminate per-frame UI RectMask2D mesh rebuilds & GC allocations in UIManager/PlayerStatus (~25% of UnityMain)
int ReplaceCall(string typeName, string methodName, string targetDeclaringType, string targetMethodName, string localHelper)
{
    var m = Method(typeName, methodName);
    int n = 0;
    var helperRef = Local(localHelper);
    foreach (var ins in m.Body.Instructions)
    {
        if ((ins.OpCode == OpCodes.Callvirt || ins.OpCode == OpCodes.Call) &&
            ins.Operand is MethodReference mr &&
            mr.DeclaringType.FullName == targetDeclaringType &&
            mr.Name == targetMethodName)
        {
            ins.OpCode = OpCodes.Call;
            ins.Operand = helperRef;
            n++;
        }
    }
    if (n < 1 && !CallsLocal(m, localHelper))
        throw new InvalidOperationException($"Expected {targetDeclaringType}.{targetMethodName} in {typeName}.{methodName}");
    return n;
}

ReplaceCall("UIManager/PlayerStatus", "RefreshEp", "UnityEngine.UI.RectMask2D", "set_padding", "SetRectMaskPaddingIfChanged");
ReplaceCall("UIManager/PlayerStatus", "RefreshEp", "UnityEngine.RectTransform", "set_anchoredPosition", "SetAnchoredPosIfChanged");
ReplaceCall("UIManager/PlayerStatus", "RefreshSp", "UnityEngine.UI.Image", "set_fillAmount", "SetImageFillIfChanged");
ReplaceCall("UIManager/PlayerStatus", "RefreshAirChance", "UnityEngine.Behaviour", "set_enabled", "SetBehaviourEnabledIfChanged");
ReplaceCall("PlayerSign", "Update", "UnityEngine.Rendering.SortingGroup", "set_sortingOrder", "SetSortingGroupOrderIfChanged");
ReplaceCall("PlayerSign", "Update", "UnityEngine.Renderer", "set_sortingOrder", "SetRendererSortOrderIfChanged");

// Fast-path UIManager/PlayerStatus.<RefreshSkillIcon>g__CheckVfx|61_0 to avoid 4 closure allocs/frame + redundant set_color
{
    var psType = TypeDef("UIManager/PlayerStatus");
    var checkVfx = psType.Methods.Single(m => m.Name.Contains("CheckVfx") && m.HasBody);
    if (!CallsLocal(checkVfx, "IsSkillColorUpToDate"))
    {
        var skillActiveField = psType.Fields.Single(f => f.Name == "SkillActive");
        var skillHoldField = psType.Fields.Single(f => f.Name == "SkillHold");
        var ctxType = TypeDef("UIManager/PlayerStatus/<>c__DisplayClass61_0");
        var spField = ctxType.Fields.Single(f => f.Name == "sp");

        var first = checkVfx.Body.Instructions[0];
        var il = checkVfx.Body.GetILProcessor();
        il.InsertBefore(first, Instruction.Create(OpCodes.Ldarg_0));
        il.InsertBefore(first, Instruction.Create(OpCodes.Ldarg_2));
        il.InsertBefore(first, Instruction.Create(OpCodes.Ldarg_3));
        il.InsertBefore(first, Instruction.Create(OpCodes.Ldfld, spField));
        il.InsertBefore(first, Instruction.Create(OpCodes.Ldsfld, skillActiveField));
        il.InsertBefore(first, Instruction.Create(OpCodes.Ldsfld, skillHoldField));
        il.InsertBefore(first, Instruction.Create(OpCodes.Call, Local("IsSkillColorUpToDate")));
        il.InsertBefore(first, Instruction.Create(OpCodes.Brfalse, first));
        il.InsertBefore(first, Instruction.Create(OpCodes.Ret));
    }

    foreach (var ins in checkVfx.Body.Instructions)
    {
        if (ins.OpCode == OpCodes.Callvirt && ins.Operand is MethodReference mr &&
            mr.DeclaringType.FullName == "UnityEngine.UI.Graphic" && mr.Name == "set_color")
        {
            ins.OpCode = OpCodes.Call;
            ins.Operand = Local("SetGraphicColorIfChanged");
        }
    }
}

// 11. Re-apply camera & ParticleSystem caps + prewarm common coin drop Items right after stage rooms load
{
    var sg0 = Method("RoomManager/<>c__DisplayClass153_0", "<StartGame>b__0");
    var il = sg0.Body.GetILProcessor();
    var itemType = TypeDef("Item");
    var gameDataType = TypeDef("GameData");
    var id2ItemDicField = gameDataType.Fields.Single(f => f.Name == "id2ItemDic");
    id2ItemDicField.Attributes = (id2ItemDicField.Attributes & ~FieldAttributes.FieldAccessMask) | FieldAttributes.Public;
    var prewarmOpen = game.ImportReference(localType.Methods.Single(m => m.Name == "PrewarmCommonItems"));
    var prewarmItem = new GenericInstanceMethod(prewarmOpen);
    prewarmItem.GenericArguments.Add(itemType);
    bool needStageHook = !CallsLocal(sg0, "OnStageRoomLoaded");
    bool needPrewarm = !CallsLocal(sg0, "PrewarmCommonItems");
    foreach (var ret in sg0.Body.Instructions.Where(i => i.OpCode == OpCodes.Ret).ToList())
    {
        if (needStageHook)
            il.InsertBefore(ret, Instruction.Create(OpCodes.Call, Local("OnStageRoomLoaded")));
        if (needPrewarm)
        {
            il.InsertBefore(ret, Instruction.Create(OpCodes.Ldsfld, id2ItemDicField));
            il.InsertBefore(ret, Instruction.Create(OpCodes.Call, prewarmItem));
        }
    }
}

// 14. Zero-LambdaCompiler fast JSON parser in GameDataAsset.Init (cuts ~35s Newtonsoft.Json reflection/JIT down to ~0.2s
//     WITHOUT altering IsSerializable flags on any game type so scene serialization stays 100% untouched!)
{
    var gdaType = TypeDef("GameDataAsset");
    var initM = Method("GameDataAsset", "Init");
    var fastJsonOpen = game.ImportReference(localType.Methods.Single(m => m.Name == "FastDeserializeJson"));
    var fastJsonGda = new GenericInstanceMethod(fastJsonOpen);
    fastJsonGda.GenericArguments.Add(gdaType);
    int replaced = 0;
    foreach (var ins in initM.Body.Instructions)
    {
        if (ins.OpCode == OpCodes.Call && ins.Operand is MethodReference mr &&
            mr.DeclaringType.FullName == "Newtonsoft.Json.JsonConvert" &&
            mr.Name == "DeserializeObject")
        {
            ins.Operand = fastJsonGda;
            replaced++;
        }
    }
    if (replaced < 1 && !CallsLocal(initM, "FastDeserializeJson"))
        throw new InvalidOperationException("Expected JsonConvert.DeserializeObject in GameDataAsset.Init");
}

// 12. Lazy-load Support/ prefabs (saves ~20s boot time + ~80-120 MiB RAM on 918 MB handhelds!)
{
    var entityObjType = TypeDef("EntityObject");
    var initM = Method("GameDataAsset", "Init");
    bool patchedSupportLoad = false;
    for (int i = 0; i < initM.Body.Instructions.Count - 1; i++)
    {
        var a = initM.Body.Instructions[i];
        var b = initM.Body.Instructions[i + 1];
        if (a.OpCode == OpCodes.Ldstr && (string)a.Operand == "Support/" &&
            b.OpCode == OpCodes.Call && b.Operand is MethodReference mr &&
            mr.DeclaringType.FullName == "UnityEngine.Resources" && mr.Name == "LoadAll")
        {
            a.OpCode = OpCodes.Ldc_I4_0;
            a.Operand = null;
            b.OpCode = OpCodes.Newarr;
            b.Operand = entityObjType;
            patchedSupportLoad = true;
            break;
        }
    }
    bool alreadyPatched = !initM.Body.Instructions.Any(i => i.OpCode == OpCodes.Ldstr && (string)i.Operand == "Support/");
    if (!patchedSupportLoad && !alreadyPatched)
        throw new InvalidOperationException("Expected Resources.LoadAll(\"Support/\") in GameDataAsset.Init");

    var getSupOpen = game.ImportReference(localType.Methods.Single(m => m.Name == "GetSupportPrefab"));
    var getSupEntity = new GenericInstanceMethod(getSupOpen);
    getSupEntity.GenericArguments.Add(entityObjType);

    foreach (var (tn, mn) in new[] { ("RoomManager", "UseSupport"), ("ChipSetting", "MakeGachaGift") })
    {
        var m = Method(tn, mn);
        int replaced = 0;
        var ins = m.Body.Instructions;
        for (int i = 0; i < ins.Count; i++)
        {
            if (ins[i].OpCode == OpCodes.Callvirt && ins[i].Operand is MethodReference mr &&
                mr.DeclaringType.FullName.Contains("Dictionary`2<System.Int32,EntityObject>") &&
                mr.Name == "get_Item")
            {
                ins[i].OpCode = OpCodes.Call;
                ins[i].Operand = getSupEntity;
                replaced++;
            }
        }
        if (replaced < 1 && !CallsLocal(m, "GetSupportPrefab"))
            throw new InvalidOperationException($"Expected id2UseSup.get_Item in {tn}.{mn}");
    }
}

// 13. Fast zero-reflection LocalizationManager.LoadLocalization (~2.1s -> ~35ms boot time)
{
    var locMgr = TypeDef("LocalizationManager");
    var locEnum = TypeDef("Localization");
    var dictField = locMgr.Fields.Single(f => f.Name == "_dict");
    var loadLoc = Method("LocalizationManager", "LoadLocalization");
    var fastOpen = game.ImportReference(localType.Methods.Single(m => m.Name == "FastLoadLocalization"));
    var fastLoc = new GenericInstanceMethod(fastOpen);
    fastLoc.GenericArguments.Add(locEnum);

    loadLoc.Body = new MethodBody(loadLoc);
    var il = loadLoc.Body.GetILProcessor();
    il.Emit(OpCodes.Ldsfld, dictField);
    il.Emit(OpCodes.Ldc_I4_0); // chs = 0
    il.Emit(OpCodes.Ldc_I4_1); // cht = 1
    il.Emit(OpCodes.Ldc_I4_2); // jpn = 2
    il.Emit(OpCodes.Ldc_I4_3); // eng = 3
    il.Emit(OpCodes.Call, fastLoc);
    il.Emit(OpCodes.Ret);
}

// 15. Speed up returning-player UiSplash logo animation 3x (~9s -> ~2.8s) while preserving first-run wizard
{
    var splashOpen = Method("UiSplash", "Open");
    if (!CallsLocal(splashOpen, "OnSplashOpen"))
    {
        var slmType = TypeDef("SaveLoadManager");
        var slmInst = slmType.Fields.Single(f => f.Name == "instance");
        var setDataField = slmType.Fields.Single(f => f.Name == "settingData");
        var setDataType = TypeDef("SaveLoadManager/SettingsData");
        var hasFileField = setDataType.Fields.Single(f => f.Name == "hasFile");
        var il = splashOpen.Body.GetILProcessor();
        foreach (var ret in splashOpen.Body.Instructions.Where(i => i.OpCode == OpCodes.Ret).ToList())
        {
            il.InsertBefore(ret, Instruction.Create(OpCodes.Ldarg_0));
            il.InsertBefore(ret, Instruction.Create(OpCodes.Ldarg_1));
            il.InsertBefore(ret, Instruction.Create(OpCodes.Ldsfld, slmInst));
            il.InsertBefore(ret, Instruction.Create(OpCodes.Ldfld, setDataField));
            il.InsertBefore(ret, Instruction.Create(OpCodes.Ldfld, hasFileField));
            il.InsertBefore(ret, Instruction.Create(OpCodes.Call, Local("OnSplashOpen")));
        }
    }
}

Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(args[2]))!);
game.Write(args[2]);
Console.WriteLine("Patched Super Alloy Crush Assembly-CSharp.dll successfully -> " + args[2]);
