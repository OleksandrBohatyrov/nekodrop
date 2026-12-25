// SPDX-License-Identifier: GPL-2.0-only
using System;
using System.IO;
using NekoDrop.Service;

int rows = 0;
foreach (string line in File.ReadLines(args[0]))
{
    var fields = line.Split('\t');
    if (fields.Length != 3) throw new Exception(line);
    var id = fields[1];
    string? expected = fields[2] == "deny" ? null : fields[2];
    if (CardCatalog.MatchActive(id)?.DeviceId != expected ||
        CardCatalog.Classify(id)?.DeviceId != expected)
        throw new Exception($"automatic selection mismatch {fields[0]}");
    if (expected is not null)
    {
        var key = expected switch {
            "B852" => "rtl8852be", "C852" => "rtl8852ce", "8922" => "rtl8922ae",
            _ => throw new Exception(line)
        };
        if (CardCatalog.ManualProfile(id, key)?.DeviceId != expected) throw new Exception(key);
    }
    else
    {
        foreach (var key in new[] { "rtl8852ae", "rtl8922ae" })
            if (CardCatalog.ManualProfile(id, key) != null) throw new Exception(key);
        foreach (var key in new[] { "rtl8852be", "rtl8852ce" })
            if (CardCatalog.ManualProfile(id, key) != null)
                Console.WriteLine($"::warning::K5 C# {fields[0]} accepted manual {key}. Hardware blocked.");
    }
    rows++;
}
if (rows != 11) throw new Exception("incomplete fixtures");
Console.WriteLine($"C# automatic selection passed for {rows} fixtures");
