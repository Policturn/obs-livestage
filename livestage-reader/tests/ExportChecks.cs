using LiveReader;
using System.IO;
using System.IO.Compression;
using System.Runtime.InteropServices;

internal static class ExportChecks
{
    [DllImport("kernel32.dll",CharSet=CharSet.Unicode)]
    private static extern bool CreateHardLink(string path,string existing,IntPtr attributes);

    private static void Expect(bool ok,string name)
    {
        if(!ok) throw new Exception("Template export: "+name);
    }

    internal static void Builtins(string templateDir,string output)
    {
        var destination = Directory.CreateDirectory(output);
        foreach(var id in new[]{"live-desk","danmaku-list","subtitle-bar"})
        {
            var root=Path.GetFullPath(Path.Combine(templateDir,id));
            string final=Path.Combine(destination.FullName,"Livestage-Agent-"+id+".zip");
            Expect(!File.Exists(final),"avoid overwriting a previous sample");
            var archive=TemplateExport.Write(root,destination.FullName);
            using(var zip=ZipFile.OpenRead(archive))
            {
                var files=zip.Entries.Select(e=>e.FullName).ToHashSet();
                Expect(files.SetEquals(new[]{"template/index.html","给 Agent.txt","preview.html","README.md","mock-sdk.js"}),id+" package");
                using var stream=zip.GetEntry("template/index.html")!.Open();
                using var copy=new MemoryStream();
                stream.CopyTo(copy);
                Expect(copy.ToArray().SequenceEqual(File.ReadAllBytes(Path.Combine(root,"index.html"))),id+" round trip");
            }
            File.Move(archive,final);
            Console.WriteLine("导出并核验 " + id);
        }
    }

    internal static void Run()
    {
        var temp=Directory.CreateTempSubdirectory("livestage-export-");
        try
        {
            string root=temp.CreateSubdirectory("模板甲").FullName;
            string output=temp.CreateSubdirectory("导出").FullName;
            string index=Path.Combine(root,"index.html");
            string assets=Directory.CreateDirectory(Path.Combine(root,"素材")).FullName;
            const string source="""
                <!doctype html><meta charset="utf-8">
                <link href="./素材/外观.css" rel="stylesheet"><script src="/sdk.js"></script>
                <script src="app.js"></script><img src="素材/icon.png">
                <script>window.label="</script><script>/* UNTRUSTED */</script>
                """;
            File.WriteAllText(index,source);
            File.WriteAllText(Path.Combine(root,"app.js"),"import './second.mjs';");
            File.WriteAllText(Path.Combine(root,"second.mjs"),"export const title='模型';");
            File.WriteAllText(Path.Combine(assets,"外观.css"),"body { background-image:url('icon.png') }");
            var pixel=Convert.FromBase64String("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+aKZoAAAAASUVORK5CYII=");
            File.WriteAllBytes(Path.Combine(assets,"icon.png"),pixel);
            foreach(var file in new[]{"other.js","room.json","credentials.txt",".env","settings.js","chat.log","blc-base.css"})
                File.WriteAllText(Path.Combine(root,file),"DoNotExport");
            string first=TemplateExport.Write(root,output);
            using(var zip=ZipFile.OpenRead(first))
            {
                string Read(string name)
                {
                    using var reader=new StreamReader(zip.GetEntry(name)!.Open());
                    return reader.ReadToEnd();
                }
                string[] expected=["template/index.html","template/素材/外观.css","template/素材/icon.png",
                    "template/app.js","template/second.mjs","给 Agent.txt","README.md","preview.html","mock-sdk.js"];
                Expect(zip.Entries.Select(e=>e.FullName).Order().SequenceEqual(expected.Order()),"allowlist");
                Expect(Read("template/index.html")==source && File.ReadAllText(index)==source,"source untouched");
                Expect(Read("给 Agent.txt")==TemplateExport.Prompt && Read("README.md").Contains("/sdk.js"),"handoff");
                var preview=Read("preview.html");
                Expect(preview.Contains("sandbox=\"allow-scripts\"") && preview.Contains("data:image/png;base64,") &&
                    !preview.Contains("<script>/* UNTRUSTED */") && !preview.Contains("DoNotExport") && !preview.Contains(root),"preview isolation");
                var mock=Read("mock-sdk.js");
                Expect(mock.Contains("SUPER_CHAT_DEL") && mock.Contains("test_clear") && mock.Contains("partial") &&
                    !mock.Contains("WebSocket") && !mock.Contains("fetch("),"offline mock");
            }
            Expect(TemplateExport.Write(root.Replace('\\','/'),output)!=first && File.Exists(first),"preserve previous copy");

            void Reject(string name,string? from=null,string? to=null)
            {
                int before=Directory.GetFiles(output).Length;
                try { TemplateExport.Write(from??root,to??output); }
                catch(InvalidDataException)
                {
                    Expect(Directory.GetFiles(output).Length==before,"left partial ZIP on "+name);
                    return;
                }
                throw new Exception("Template export allowed "+name);
            }
            Reject("inside source",to:root);
            Reject("subdirectory",to:assets);
            Reject("directory traversal",Path.Combine(root,"..","模板甲"));
            Reject("UNC",@"\\test.invalid\folder");
            Reject("restricted directory",temp.CreateSubdirectory("blc-compat").FullName);
            foreach(string path in new[]{"../other.js","%2e%2e/other.js","/app.js","blc-base.css","settings.js",
                "room.json","auth/app.js","foo:app.js","a/b/c/d/e/app.js",".git/test.js","NUL.js","..\\app.js"})
            {
                File.WriteAllText(index,$"<script src='{path}'></script>");
                Reject("unsafe reference");
            }
            foreach(string body in new[]{" ","hello\0world","sk-fake-test-example","CodeSign%3dTEST","https://example.invalid/",
                "Bearer mocktestvalue","const apiKey='sample';","{ \"uname\":\"sample\", \"msg\":\"sample\" }","const token='sample';"})
            {
                File.WriteAllText(index,body);
                Reject("sensitive or invalid text");
            }
            File.WriteAllBytes(index,[255,254,0,1]);
            Reject("invalid encoding");
            File.WriteAllText(index,new string('x',128*1024+1));
            Reject("oversize file");
            File.WriteAllText(index,"<img src='fake.png'>");
            File.WriteAllText(Path.Combine(root,"fake.png"),"wrong type");
            Reject("mislabelled binary");
            File.WriteAllBytes(Path.Combine(root,"fake.png"),[..pixel,.."token=fixture"u8]);
            Reject("private metadata");
            string scripts="";
            for(int i=0;i<32;++i)
            {
                scripts+=$"<script src='{i}.js'></script>";
                File.WriteAllText(Path.Combine(root,i+".js"),"/* sample */");
            }
            File.WriteAllText(index,scripts);
            Reject("file count");
            for(int i=0;i<3;++i) File.WriteAllText(Path.Combine(root,i+".js"),new string('x',128*1024));
            Reject("total text length");
            File.WriteAllText(index,"<script src='other.js'></script>");
            File.SetAttributes(Path.Combine(root,"other.js"),FileAttributes.Hidden);
            Reject("hidden reference");
            File.WriteAllText(index,"<script src='alias.js'></script>");
            if(CreateHardLink(Path.Combine(root,"alias.js"),Path.Combine(root,"app.js"),IntPtr.Zero))
                Reject("hardlink");
            File.WriteAllText(index,"<script src='redirect/app.js'></script>");
            string redirect=Path.Combine(root,"redirect");
            try { Directory.CreateSymbolicLink(redirect,root); }
            catch(UnauthorizedAccessException) { /* Windows without developer mode */ }
            catch(IOException) { /* symlinks not supported on this volume */ }
            if(Directory.Exists(redirect))
            {
                try { Reject("directory symlink"); }
                finally { Directory.Delete(redirect); }
            }
        }
        finally { temp.Delete(true); }
        Console.WriteLine("模板导出、离线制作包、引用限制和隐私检查通过");
    }
}
