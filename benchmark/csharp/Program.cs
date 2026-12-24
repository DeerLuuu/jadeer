using System.Diagnostics;
using System.Globalization;
using System.Runtime;
using System.Runtime.InteropServices;
using System.Text.Json;

// Cross-language benchmark workloads for the Jadeer benchmark suite.
// Run: dotnet Benchmark.dll <workload> --n <N> --live <LIVE>

static class Program
{
    static string Checksum(long acc, int? retained = null) =>
        retained is null ? acc.ToString(CultureInfo.InvariantCulture)
                         : $"{acc.ToString(CultureInfo.InvariantCulture)} {retained.Value.ToString(CultureInfo.InvariantCulture)}";

    static string RunClosure(int n)
    {
        long acc = 0;
        for (int i = 0; i < n; i++)
        {
            int x = i;
            Func<int, int> f = y => x + y;
            acc += f(1);
        }
        return Checksum(acc);
    }

    static string RunContainer(int n)
    {
        long acc = 0;
        for (int i = 0; i < n; i++)
        {
            int[] a = { i, i + 1, i + 2 };
            var d = new Dictionary<string, int> { ["k"] = i };
            acc += a[1] + d["k"];
        }
        return Checksum(acc);
    }

    static string RunString(int n)
    {
        const string baseStr = "abcdefghij";
        long acc = 0;
        for (int i = 0; i < n; i++)
        {
            string s = baseStr + baseStr;
            string t = s + baseStr;
            acc += t.Length;
        }
        return Checksum(acc);
    }

    static string RunRetained(int n)
    {
        var keep = new List<Func<int, int>>();
        long acc = 0;
        for (int i = 0; i < n; i++)
        {
            int x = i;
            Func<int, int> f = y => x + y;
            acc += f(1);
            if (i % 64 == 0) keep.Add(f);
        }
        return Checksum(acc, keep.Count);
    }

    static string RunLiveSet(int n, int liveCount)
    {
        var live = new List<Box>(liveCount);
        for (int i = 0; i < liveCount; i++) live.Add(new Box { V = i });
        long acc = 0;
        for (int i = 0; i < n; i++)
        {
            int[] t = { i, i + 1 };
            Box b = live[i % liveCount];
            acc += t[0] + b.V;
            GC.KeepAlive(t);
        }
        return Checksum(acc);
    }

    static string RunCpuLoop(int n)
    {
        long acc = 0;
        for (int i = 0; i < n; i++)
            acc += ((long)i * 7 + 3) % 1000003;
        return Checksum(acc);
    }

    static double? GetTotalPauseMs()
    {
        var m = typeof(GC).GetMethod("GetTotalPauseDuration", Type.EmptyTypes);
        if (m is null) return null;
        try
        {
            var ts = m.Invoke(null, null);
            return ts is TimeSpan t ? t.TotalMilliseconds : null;
        }
        catch { return null; }
    }

    static int Main(string[] args)
    {
        if (args.Length == 0 || args[0] is "-h" or "--help")
        {
            Console.Error.WriteLine("usage: Benchmark <closure_churn|container_churn|string_churn|retained_churn|live_set_churn|cpu_loop> [--n N] [--live LIVE]");
            return 2;
        }
        string workload = args[0];
        int n = 500_000;
        int live = 30_000;
        for (int i = 1; i < args.Length; i++)
        {
            if (args[i] == "--n" && i + 1 < args.Length) n = int.Parse(args[++i], CultureInfo.InvariantCulture);
            else if (args[i] == "--live" && i + 1 < args.Length) live = int.Parse(args[++i], CultureInfo.InvariantCulture);
            else
            {
                Console.Error.WriteLine($"unknown argument: {args[i]}");
                return 2;
            }
        }
        if (n <= 0 || live <= 0)
        {
            Console.Error.WriteLine("--n and --live must be positive");
            return 2;
        }

        int g0 = GC.CollectionCount(0), g1 = GC.CollectionCount(1), g2 = GC.CollectionCount(2);
        long alloc0 = GC.GetTotalAllocatedBytes(precise: true);
        double? pause0 = GetTotalPauseMs();
        var sw = Stopwatch.StartNew();
        string checksum = workload switch
        {
            "closure_churn" => RunClosure(n),
            "container_churn" => RunContainer(n),
            "string_churn" => RunString(n),
            "retained_churn" => RunRetained(n),
            "live_set_churn" => RunLiveSet(n, live),
            "cpu_loop" => RunCpuLoop(n),
            _ => throw new ArgumentException($"unknown workload: {workload}")
        };
        sw.Stop();
        double? pause1 = GetTotalPauseMs();
        long alloc1 = GC.GetTotalAllocatedBytes(precise: true);

        var result = new Dictionary<string, object?>
        {
            ["language"] = "csharp",
            ["runtime"] = RuntimeInformation.FrameworkDescription,
            ["arch"] = RuntimeInformation.ProcessArchitecture.ToString(),
            ["workload"] = workload,
            ["n"] = n,
            ["live"] = live,
            ["checksum"] = checksum,
            ["work_ms"] = sw.Elapsed.TotalMilliseconds,
            ["allocated_bytes"] = alloc1 - alloc0,
            ["gc_gen0"] = GC.CollectionCount(0) - g0,
            ["gc_gen1"] = GC.CollectionCount(1) - g1,
            ["gc_gen2"] = GC.CollectionCount(2) - g2,
            ["gc_total_pause_ms"] = pause0.HasValue && pause1.HasValue ? pause1.Value - pause0.Value : null,
            ["server_gc"] = GCSettings.IsServerGC,
            ["latency_mode"] = GCSettings.LatencyMode.ToString()
        };
        Console.WriteLine(JsonSerializer.Serialize(result));
        return 0;
    }
}

sealed class Box
{
    public int V;
}
