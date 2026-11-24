// fxr1tool: read / write / convert DS1 (PTDE, 32-bit) and DSR (64-bit) FXR1 effect files.
//   gate <dir> [--wide]           read+write every .ffx in dir, report byte-identical count
//   dump <ffx>                    canonical text dump of the object tree (for diffs)
//   convert <in> <out> [--mult m] [--like dsr.ffx] [--unk5b n]   PTDE narrow -> DSR wide
//   gateb <ptde dir> <dsr dir>    convert every shared effect with its DSR twin's DS1R members, compare bytes
//   survey <dir> <out.json>       most common value of every DS1R-only field per ActionData type
//   refs <ffx>                    texture / model / effect / sound ids an effect references
using System;
using System.Collections;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Text;
using System.Text.Json;
using SoulsFormats;

static class Program
{
    const BindingFlags BF = BindingFlags.Public | BindingFlags.Instance;

    static int Main(string[] a)
    {
        try
        {
            switch (a[0])
            {
                case "gate": return Gate(a[1]);
                case "dump": Console.Write(Dump(FXR1.Read(File.ReadAllBytes(a[1])))); return 0;
                case "convert": return Convert(a[1], a[2], a.Skip(3).ToArray());
                case "gateb": return GateB(a[1], a[2]);
                case "gatec": return GateC(a[1]);
                case "survey": return Survey(a[1], a[2]);
                case "refs": Refs(a[1]); return 0;
                case "arity": return Arity(a[1]);
                case "roundtrip": File.WriteAllBytes(a[2], FXR1.Read(File.ReadAllBytes(a[1])).Write()); return 0;
            }
        }
        catch (Exception e) { Console.Error.WriteLine(e); return 2; }
        Console.Error.WriteLine("unknown command");
        return 1;
    }

    // per action type (FXAction and ActionCallNode): how many parameter nodes its container holds, and in how
    // many effects; prints "kind type: count=uses ..." lines for diffing PTDE against DSR
    static int Arity(string dir)
    {
        var t = new SortedDictionary<string, SortedDictionary<int, int>>();
        void Add(string k, int n)
        {
            if (!t.TryGetValue(k, out var d)) t[k] = d = new SortedDictionary<int, int>();
            d[n] = d.GetValueOrDefault(n) + 1;
        }
        foreach (var f in Directory.GetFiles(dir, "*.ffx"))
            foreach (var o in AllObjects(FXR1.Read(File.ReadAllBytes(f))))
            {
                if (o is FXR1.FXAction act && act.Container?.FXNodes != null) Add($"action {act.ActionType:D4}", act.Container.FXNodes.Count);
                if (o is FXR1.FXNode.ActionCallNode ac && ac.Container?.FXNodes != null) Add($"call   {ac.ActionType:D4}", ac.Container.FXNodes.Count);
            }
        foreach (var kv in t)
            Console.WriteLine($"{kv.Key}: {string.Join(" ", kv.Value.Select(x => $"{x.Key}={x.Value}"))}");
        // the point light (call 24): what DSR's 13th parameter holds
        var last = new SortedDictionary<string, int>();
        foreach (var f in Directory.GetFiles(dir, "*.ffx"))
            foreach (var o in AllObjects(FXR1.Read(File.ReadAllBytes(f))))
                if (o is FXR1.FXNode.ActionCallNode ac && ac.ActionType == 24 && ac.Container.FXNodes.Count == 13)
                {
                    var n = ac.Container.FXNodes[12];
                    var k = n is FXR1.FXNode.IntNode i ? $"IntNode {i.Value}" : n.GetType().Name;
                    last[k] = last.GetValueOrDefault(k) + 1;
                }
        if (last.Count > 0) Console.WriteLine("light param 13: " + string.Join(" ", last.Select(x => $"[{x.Key}]={x.Value}")));
        return 0;
    }

    static int Gate(string dir)
    {
        int ok = 0, diff = 0, fail = 0;
        foreach (var f in Directory.GetFiles(dir, "*.ffx").OrderBy(x => x))
        {
            var b = File.ReadAllBytes(f);
            try
            {
                var w = FXR1.Read(b).Write();
                if (w.AsSpan().SequenceEqual(b)) ok++;
                else
                {
                    diff++;
                    int i = 0; while (i < Math.Min(w.Length, b.Length) && w[i] == b[i]) i++;
                    Console.WriteLine($"DIFF {Path.GetFileName(f)} len {b.Length}->{w.Length} first@0x{i:X}");
                }
            }
            catch (Exception e) { fail++; Console.WriteLine($"FAIL {Path.GetFileName(f)} {e.GetType().Name}: {e.Message.Split('\n')[0]}"); }
        }
        Console.WriteLine($"identical {ok}  differ {diff}  failed {fail}");
        return diff + fail == 0 ? 0 : 3;
    }

    // ------------------------------------------------------------------ canonical dump
    static string Dump(object root)
    {
        var sb = new StringBuilder();
        var seen = new Dictionary<object, string>(ReferenceEqualityComparer.Instance);
        void Walk(object o, string path, int depth)
        {
            if (o == null) { sb.Append(' ', depth * 2).Append(path).Append(" = null\n"); return; }
            var t = o.GetType();
            if (t.IsPrimitive || o is string || t.IsEnum)
            {
                string v = o is float fl ? fl.ToString("R") : o.ToString();
                sb.Append(' ', depth * 2).Append(path).Append(" = ").Append(v).Append('\n');
                return;
            }
            if (seen.TryGetValue(o, out var at)) { sb.Append(' ', depth * 2).Append(path).Append(" -> ").Append(at).Append('\n'); return; }
            seen[o] = path;
            if (o is IList list)
            {
                sb.Append(' ', depth * 2).Append(path).Append($" [{list.Count}]\n");
                for (int i = 0; i < list.Count; i++) Walk(list[i], $"[{i}]", depth + 1);
                return;
            }
            sb.Append(' ', depth * 2).Append(path).Append(" : ").Append(t.Name).Append('\n');
            foreach (var m in Members(t))
            {
                if (m.Name == "XID" || m.Name == "DEBUG_SizeOnRead") continue;
                Walk(Get(m, o), m.Name, depth + 1);
            }
        }
        Walk(root, "FXR1", 0);
        return sb.ToString();
    }

    static IEnumerable<MemberInfo> Members(Type t)
    {
        if (t == typeof(FXR1))
            return new MemberInfo[] { t.GetProperty("Wide"), t.GetProperty("Unk1"), t.GetProperty("Unk2"), t.GetProperty("RootFXNode") };
        return t.GetFields(BF).Cast<MemberInfo>()
            .Concat(t.GetProperties(BF).Where(p => p.GetIndexParameters().Length == 0 && p.CanWrite))
            .OrderBy(m => m.MetadataToken);
    }

    static object Get(MemberInfo m, object o) => m is FieldInfo f ? f.GetValue(o) : ((PropertyInfo)m).GetValue(o);

    // every object reachable from the root
    // skipWide: do not descend into the wide-only (DS1R) members, so a PTDE effect and its DSR twin pair up
    static List<object> AllObjects(object root, bool skipWide = false)
    {
        var seen = new HashSet<object>(ReferenceEqualityComparer.Instance);
        var outl = new List<object>();
        void Walk(object o)
        {
            if (o == null) return;
            var t = o.GetType();
            if (t.IsPrimitive || o is string || t.IsEnum) return;
            if (!seen.Add(o)) return;
            outl.Add(o);
            if (o is IList list) { foreach (var x in list) Walk(x); return; }
            if (!(t.FullName ?? "").StartsWith("SoulsFormats")) return;
            foreach (var m in Members(t))
                if (!(skipWide && WideOnly.Contains(m.Name))) Walk(Get(m, o));
        }
        Walk(root);
        return outl;
    }

    static bool IsDs1rField(MemberInfo m) => m.Name.StartsWith("DS1R");

    // ------------------------------------------------------------------ DS1R-only field defaults
    static int Survey(string dir, string outJson)
    {
        // key: "<ActionData type name>.<field>" -> value text -> count
        var counts = new Dictionary<string, Dictionary<string, int>>();
        foreach (var f in Directory.GetFiles(dir, "*.ffx"))
        {
            FXR1 fx;
            try { fx = FXR1.Read(File.ReadAllBytes(f)); } catch { continue; }
            foreach (var o in AllObjects(fx))
            {
                var t = o.GetType();
                if (!(t.FullName ?? "").StartsWith("SoulsFormats")) continue;
                foreach (var m in Members(t).Where(IsDs1rField))
                {
                    var key = t.Name + "." + m.Name;
                    var v = Get(m, o);
                    var text = v is FXR1.DS1RExtraNodes ex ? Dump(ex).Replace("FXR1 : DS1RExtraNodes\n", "") : Dump(v);
                    if (!counts.TryGetValue(key, out var d)) counts[key] = d = new Dictionary<string, int>();
                    d[text] = d.GetValueOrDefault(text) + 1;
                }
            }
        }
        var report = counts.OrderBy(k => k.Key).ToDictionary(k => k.Key,
            k => k.Value.OrderByDescending(x => x.Value).Select(x => new { count = x.Value, value = x.Key }).ToList());
        File.WriteAllText(outJson, JsonSerializer.Serialize(report, new JsonSerializerOptions { WriteIndented = true }));
        foreach (var k in report)
            Console.WriteLine($"{k.Key}: {k.Value.Count} distinct, top {k.Value[0].count}/{k.Value.Sum(x => x.count)}");
        return 0;
    }

    // ------------------------------------------------------------------ narrow -> wide
    // The wide-only (DS1R) members are: DS1RData (DS1RExtraNodes: colour mod R/G/B/A + mult, Unk6-11) on the
    // particle ActionData types, 66.DS1R_Unk5B, 71.DS1R_UnkA1-4 and 108.DS1R_Unk8B. (DS1R_Unk0/Unk2/Unk12 are
    // read in both layouts and are left as PTDE has them.) Defaults: neutral colour mod (1,1,1,1) x mult
    // (default 1 = PTDE look), Unk6-11 = 0, and the only / most common vanilla DSR value of the scalars
    // (survey: UnkA1 4 in 1224/1476, A2-A4 always 0, Unk8B 0 in 141/142, Unk5B one value).
    // --like <dsr.ffx>: if the DSR file has the same object structure, copy its DS1R members instead (used
    // for gate B: a PTDE effect QLOC only mechanically converted must then come out byte-identical).
    static readonly HashSet<string> WideOnly = new HashSet<string> { "DS1RData", "DS1R_Unk5B", "DS1R_UnkA1", "DS1R_UnkA2", "DS1R_UnkA3", "DS1R_UnkA4", "DS1R_Unk8B" };

    static int Convert(string inPath, string outPath, string[] opts)
    {
        float mult = 1f; string like = null; int unkA1 = 4, unk5B = int.MinValue;
        for (int i = 0; i < opts.Length; i++)
        {
            if (opts[i] == "--mult") mult = float.Parse(opts[++i], System.Globalization.CultureInfo.InvariantCulture);
            else if (opts[i] == "--like") like = opts[++i];
            else if (opts[i] == "--unk5b") unk5B = int.Parse(opts[++i]);
            else throw new ArgumentException(opts[i]);
        }
        var fx = FXR1.Read(File.ReadAllBytes(inPath));
        if (fx.Wide) throw new InvalidDataException("input is already 64-bit");
        int lights = FixLights(fx);
        if (lights > 0) Console.WriteLine($"  point light calls given DSR's 13th parameter: {lights}");
        var objs = AllObjects(fx, true);
        List<object> twin = null;
        if (like != null && File.Exists(like))
        {
            var t = AllObjects(FXR1.Read(File.ReadAllBytes(like)), true);
            if (t.Count == objs.Count && t.Zip(objs).All(p => p.First.GetType() == p.Second.GetType())) twin = t;
        }
        int filled = 0;
        for (int k = 0; k < objs.Count; k++)
        {
            var o = objs[k]; var t = o.GetType();
            if (!(t.FullName ?? "").StartsWith("SoulsFormats")) continue;
            foreach (var m in Members(t).Where(m => WideOnly.Contains(m.Name)))
            {
                object v;
                if (twin != null) v = Get(m, twin[k]);
                else if (m.Name == "DS1RData")
                    v = new FXR1.DS1RExtraNodes
                    {
                        DS1R_ColorModR = new FXR1.FXField.ConstFloat(1f), DS1R_ColorModG = new FXR1.FXField.ConstFloat(1f),
                        DS1R_ColorModB = new FXR1.FXField.ConstFloat(1f), DS1R_ColorModA = new FXR1.FXField.ConstFloat(1f),
                        DS1R_ColorModMult = new FXR1.FXField.ConstFloat(mult),
                    };
                else if (m.Name == "DS1R_UnkA1") v = unkA1;
                else if (m.Name == "DS1R_Unk5B")
                {
                    if (unk5B == int.MinValue) throw new InvalidDataException("ActionData 66 needs --unk5b (see survey)");
                    v = unk5B;
                }
                else v = 0;
                Set(m, o, v);
                filled++;
            }
        }
        lastFilled = filled;
        fx.Wide = true;
        var bytes = fx.Write();
        File.WriteAllBytes(outPath, bytes);
        // self-check: reads back wide, same object structure, and re-writes byte-identically
        var back = FXR1.Read(bytes);
        if (!back.Wide || AllObjects(back, true).Count != objs.Count) throw new InvalidDataException("read-back mismatch");
        if (!back.Write().AsSpan().SequenceEqual(bytes)) throw new InvalidDataException("re-write not stable");
        Console.WriteLine($"converted {Path.GetFileName(inPath)}: {filled} DS1R members {(twin != null ? "from twin" : "default")}, {bytes.Length} bytes");
        return 0;
    }

    // gate C: every vanilla DSR effect -> written narrow (32-bit) -> converted back to wide with its own DS1R
    // members -> must equal the vanilla file (modulo the 0xCDCDCDCD padding words). Exercises the DS1R member
    // placement of the narrow->wide path on all 1331 effects, including every ActionData type that has them.
    static int GateC(string dsrDir)
    {
        int same = 0, diff = 0, fail = 0, members = 0;
        var n = Path.GetTempFileName(); var w = Path.GetTempFileName();
        foreach (var f in Directory.GetFiles(dsrDir, "*.ffx").OrderBy(x => x))
        {
            try
            {
                var fx = FXR1.Read(File.ReadAllBytes(f));
                fx.Wide = false;
                File.WriteAllBytes(n, fx.Write());
                var so = Console.Out; Console.SetOut(TextWriter.Null);
                Convert(n, w, new[] { "--like", f });
                Console.SetOut(so);
                if (MaskedEqual(File.ReadAllBytes(w), File.ReadAllBytes(f))) { same++; members += lastFilled; }
                else { diff++; Console.WriteLine($"DIFF {Path.GetFileName(f)}"); }
            }
            catch (Exception e) { fail++; Console.WriteLine($"FAIL {Path.GetFileName(f)} {e.Message.Split('\n')[0]}"); }
        }
        File.Delete(n); File.Delete(w);
        Console.WriteLine($"identical {same} ({members} DS1R members re-inserted)  differ {diff}  failed {fail}");
        return 0;
    }

    // equal except 4-byte words where the vanilla file has the 0xCDCDCDCD padding (uninitialised high half of a
    // 64-bit varint) and ours has 0
    static bool MaskedEqual(byte[] ours, byte[] vanilla)
    {
        if (ours.Length != vanilla.Length || ours.Length % 4 != 0) return false;
        for (int i = 0; i < ours.Length; i += 4)
        {
            uint a = BitConverter.ToUInt32(ours, i), b = BitConverter.ToUInt32(vanilla, i);
            if (a != b && !(a == 0 && b == 0xCDCDCDCD)) return false;
        }
        return true;
    }

    static int lastFilled;

    // DSR's point light (ActionCallNode 24) takes 13 parameters, PTDE's 12: all 245 of DSR's light calls have
    // a 13th IntNode (value 0 in 244, 1 in one); PTDE's 79 have 12. Append IntNode(0) (from `arity`).
    static int FixLights(FXR1 fx)
    {
        int n = 0;
        foreach (var o in AllObjects(fx, true))
            if (o is FXR1.FXNode.ActionCallNode ac && ac.ActionType == 24 && ac.Container?.FXNodes?.Count == 12)
            {
                ac.Container.FXNodes.Add(new FXR1.FXNode.IntNode { Value = 0 });
                n++;
            }
        return n;
    }

    static void Set(MemberInfo m, object o, object v)
    {
        if (m is FieldInfo f) f.SetValue(o, v); else ((PropertyInfo)m).SetValue(o, v);
    }

    // gate B: convert every PTDE effect that also exists in DSR, using the DSR twin's DS1R members, and count
    // byte-identical results (= effects QLOC only converted; proves the wide writer matches the game's tool)
    static int GateB(string ptdeDir, string dsrDir)
    {
        int withDs1r = 0, ds1rMembers = 0;
        int same = 0, maskedSame = 0, structDiff = 0, byteDiff = 0, fail = 0;
        var tmp = Path.GetTempFileName();
        foreach (var f in Directory.GetFiles(ptdeDir, "*.ffx").OrderBy(x => x))
        {
            var d = Path.Combine(dsrDir, Path.GetFileName(f));
            if (!File.Exists(d)) continue;
            try
            {
                var pf = FXR1.Read(File.ReadAllBytes(f)); FixLights(pf);
                var p = AllObjects(pf, true);
                var q = AllObjects(FXR1.Read(File.ReadAllBytes(d)), true);
                if (p.Count != q.Count || !p.Zip(q).All(x => x.First.GetType() == x.Second.GetType())) { structDiff++; continue; }
                var so = Console.Out; Console.SetOut(TextWriter.Null);
                Convert(f, tmp, new[] { "--like", d });
                Console.SetOut(so);
                var ours = File.ReadAllBytes(tmp); var theirs = File.ReadAllBytes(d);
                if (ours.AsSpan().SequenceEqual(theirs)) same++;
                else if (MaskedEqual(ours, theirs)) { maskedSame++; if (lastFilled > 0) { withDs1r++; ds1rMembers += lastFilled; } }
                else
                {
                    byteDiff++;
                    // same bytes apart from values? compare dumps
                    var a = Dump(FXR1.Read(File.ReadAllBytes(tmp))); var b = Dump(FXR1.Read(File.ReadAllBytes(d)));
                    var la = a.Split('\n'); var lb = b.Split('\n');
                    int nd = la.Zip(lb).Count(x => x.First != x.Second) + Math.Abs(la.Length - lb.Length);
                    Console.WriteLine($"BYTES {Path.GetFileName(f)}  dump lines differing: {nd}  ({(new FileInfo(tmp).Length)} vs {new FileInfo(d).Length})");
                }
            }
            catch (Exception e) { fail++; Console.WriteLine($"FAIL {Path.GetFileName(f)} {e.Message.Split('\n')[0]}"); }
        }
        File.Delete(tmp);
        Console.WriteLine($"byte-identical {same}  identical-but-garbage-words {maskedSame}  value-differences {byteDiff}  structure-differs {structDiff}  failed {fail}");
        Console.WriteLine($"  of the identical ones, {withDs1r} carry DS1R members ({ds1rMembers} members)");
        return 0;
    }

    // ------------------------------------------------------------------ referenced resources
    static void Refs(string path)
    {
        var fx = FXR1.Read(File.ReadAllBytes(path));
        var hits = new SortedSet<string>();
        foreach (var o in AllObjects(fx))
        {
            var t = o.GetType();
            if (o is FXR1.FXNode.EffectCallNode ec) hits.Add($"effectcall {ec.EffectID}");
            if (o is FXR1.FXNode.EffectCreateNode133 c133) hits.Add($"effect133 {c133.EffectID}");
            if (o is FXR1.FXNode.EffectCreateNode134 c134) hits.Add($"effect134 {c134.EffectID}");
            if (o is FXR1.FXActionData ad) hits.Add($"actiondata {ad.Type} {t.Name}");
            if (!(t.FullName ?? "").StartsWith("SoulsFormats")) continue;
            foreach (var m in Members(t))
            {
                var n = m.Name.ToLowerInvariant();
                if ((n.Contains("texture") || n.Contains("model") || n.Contains("sound") || n.Contains("effectid")) && Get(m, o) is int v)
                    hits.Add($"{t.Name}.{m.Name} {v}");
            }
        }
        foreach (var h in hits) Console.WriteLine(h);
    }
}
