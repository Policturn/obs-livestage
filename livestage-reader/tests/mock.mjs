// Isolated loopback only. The reader's test binary has no audible playback path.
import { startUpstream } from "../../obs-livestage/scripts/mock/upstream.mjs";
import { makeEvent } from "../../obs-livestage/scripts/mock/events.mjs";
import { spawn } from "node:child_process";
import { setTimeout as delay } from "node:timers/promises";
import { once } from "node:events";
import { fileURLToPath } from "node:url";
import assert from "node:assert/strict";
import {createServer} from "node:http";
import {createHash} from "node:crypto";

const fixture=await startUpstream({prefix:"/livestage-mock"});
const app=spawn("dotnet",[fileURLToPath(new URL("bin/Release/net8.0-windows/ReaderChecks.dll",import.meta.url)),fixture.port],
 {stdio:"inherit",windowsHide:true});
const exit=once(app,"exit");
const wait=async n=>{
    for(let t=0;t<300 && app.exitCode===null;t++){
        if(fixture.stats.A.auth===n) return;
        await delay(30);
    }
    throw new Error("未完成模拟握手");
};
try{
    await wait(1);
    const room={sequence:0,id:101};
    for(const format of ["plain","zlib","brotli","zlib-packets","brotli-packets"])
        fixture.send("A",["DM","GIFT","GUARD","SUPER_CHAT","SUPER_CHAT_DEL"].map(t=>makeEvent(room,t)),format);
    await delay(650);
    fixture.drop("A");
    await wait(2);
    fixture.send("A",makeEvent(room,"DM","重连成功"));
    assert.equal((await exit)[0],0);
    assert.equal(fixture.stats.A.online,0);
    const ui = spawn("dotnet",[fileURLToPath(new URL("bin/Release/net8.0-windows/ReaderChecks.dll",import.meta.url)),"--ui",fixture.port],
        {stdio:["ignore","pipe","inherit"],windowsHide:true,timeout:24000});
    const finished = once(ui,"exit");
    ui.stdout.setEncoding("utf8");
    ui.stdout.on("data",chunk=>{
        process.stdout.write(chunk);
        if(chunk.includes("UI:silent")) fixture.send("A",makeEvent(room,"DM","大家晚上好呀"));
        if(chunk.includes("UI:batch")) fixture.send("A",[
            makeEvent(room,"DM","今天也来打卡了！"),makeEvent(room,"DM","前排报道"),
            makeEvent(room,"SUPER_CHAT","这段好精彩，下次还想看！"),makeEvent(room,"DM","收到，画面很清楚"),
        ],"brotli-packets");
        if(chunk.includes("UI:withdraw")) fixture.send("A",makeEvent(room,"SUPER_CHAT_DEL"));
    });
    assert.equal((await finished)[0],0);
    assert.equal(fixture.stats.A.online,0);
} finally {
    if(app.exitCode===null) app.kill();
    await fixture.close();
}

// A fake /events endpoint on a fresh ephemeral port. Never contact a running plugin.
const feed=createServer();
feed.on("upgrade",(req,socket)=>{
    assert.equal(req.url,"/events");
    const accept=createHash("sha1").update(req.headers["sec-websocket-key"]+"258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest("base64");
    socket.on("error",()=>socket.destroy());
    socket.write("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: "+accept+"\r\n\r\n");
    function emit(obj){
        const body=Buffer.from(JSON.stringify(obj));
        assert.ok(body.length<126);
        socket.write(Buffer.concat([Buffer.from([129,body.length]),body]));
    }
    emit({type:"hello",v:1});
    emit({type:"danmaku",test:true,data:{cmd:"DM",msg:"忽略"}});
    emit({type:"caption",data:{text:"忽略"}});
    emit({type:"danmaku",provider:{roomId:"101"},data:{cmd:"DM",msg:"甲"}});
    emit({type:"danmaku",provider:{roomId:"202"},data:{cmd:"DM",msg:"乙"}});
    socket.on("end",()=>socket.destroy());
    socket.setTimeout(8000,()=>socket.destroy());
});
feed.listen(0,"127.0.0.1");
await once(feed,"listening");
try{
    const sub=spawn("dotnet",[fileURLToPath(new URL("bin/Release/net8.0-windows/ReaderChecks.dll",import.meta.url)),"--feed",feed.address().port],
        {stdio:"inherit",windowsHide:true,timeout:12000});
    assert.equal((await once(sub,"exit"))[0],0);
}finally{feed.close();}
