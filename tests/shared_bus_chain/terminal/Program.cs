// A virtual terminal for chain.py: SharpIsoTerm's, on the task controller's port.
using SharpIsoTerm;

void Say(string text)
{
    lock (Console.Out) { Console.WriteLine(text); Console.Out.Flush(); }
}

var link = new AowLink("127.0.0.1", 2323, "the chain's trial");
var stack = new VirtualTerminalStack(new VirtualTerminalOptions { Send = link.Send, Log = (level, text) => Say($"log {level} {text}"), LogLevel = 3 });
VirtualTerminal terminal = stack.Terminals[0];
IReadOnlyList<WorkingSetInfo> sets = [];
terminal.WorkingSetsChanged += (shown, all) => sets = all;
terminal.PoolLoaded += (address, objects) => Say($"pages of {address:X2}: {objects} objects");
terminal.PoolRejected += (address, id) => Say($"refused {address:X2} at {id}");
terminal.ImplementLost += (address, why) => Say($"lost {address:X2}: {why}");
link.Connected += gateway => Say($"linked {gateway.Name}");
link.Disconnected += (why, text) => Say($"down {why} {text}");
stack.HandlerFailed += e => Say("error " + e);
stack.Attach(link);
stack.Start();
link.Start();
while (Console.ReadLine() is { } line)
{
    string[] order = line.Split(' ');
    if (order[0] == "show")
    {
        WorkingSetInfo? set = sets.FirstOrDefault(s => s.Address == Convert.ToInt32(order[1], 16));
        Say($"show {order[1]}: {set != null && await terminal.ActivateAsync(set.Name)}");
    }
    else if (order[0] == "key")
    {
        ushort key = ushort.Parse(order[1]);
        bool pressed = await terminal.SoftKeyAsync(key, KeyState.Pressed);
        await Task.Delay(150);
        Say($"key {key}: {pressed} {await terminal.SoftKeyAsync(key, KeyState.Released)}");
    }
}
