namespace GoBattleControl;
internal sealed record LaunchOptions(string? Host=null,string? Key=null,string? KnownHosts=null,bool Help=false)
{
    public const string HelpText="GoBattleControl.exe [--host user@host] [--key \"秘密鍵のパス\"] [--known-hosts \"検証済みknown_hostsのパス\"]\n\n--help : この説明を表示\n\n指定値は接続画面に入力されます。自動接続はしません。パスワード・トークンを引数には指定できません。";
    internal static string DefaultKey(string profile,Func<string,bool> exists)
    {
        var preferred=System.IO.Path.Combine(profile,".ssh","id_ed25519_hkserver");
        return exists(preferred)?preferred:System.IO.Path.Combine(profile,".ssh","id_ed25519");
    }
    public static LaunchOptions Parse(string[] args)
    {
        string? host=null,key=null,known=null;bool help=false;var seen=new HashSet<string>(StringComparer.Ordinal);
        for(int i=0;i<args.Length;i++)
        {
            var name=args[i];if(name=="--help"){help=true;continue;}
            if(name is not ("--host" or "--key" or "--known-hosts")||!seen.Add(name)||++i>=args.Length||string.IsNullOrWhiteSpace(args[i])||args[i].StartsWith("--",StringComparison.Ordinal))throw new ArgumentException("Invalid launch arguments");
            switch(name){case "--host":host=args[i];break;case "--key":key=args[i];break;case "--known-hosts":known=args[i];break;}
        }
        if(host!=null&&!System.Text.RegularExpressions.Regex.IsMatch(host,"^[a-zA-Z0-9_][a-zA-Z0-9_.-]*@[a-zA-Z0-9][a-zA-Z0-9_.-]*$"))throw new ArgumentException("Invalid SSH host");
        return new(host,key,known,help);
    }
}
