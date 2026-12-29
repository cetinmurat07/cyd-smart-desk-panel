#pragma once
// Settings and video upload pages opened from a phone

const char PAGE_HEAD[] PROGMEM = R"HTML(<!doctype html><html lang="en"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>CYD Panel</title>
<style>body{font:16px system-ui;max-width:480px;margin:auto;padding:16px}
input,button{font:inherit;width:100%;box-sizing:border-box;padding:10px;margin:4px 0 12px}
input[type=checkbox]{width:auto;margin-right:8px}label{display:block}a{margin-right:14px}
button{background:#0b6e4f;color:#fff;border:0;border-radius:8px}progress{width:100%}</style>
<p><a href="/">Settings</a><a href="/ha">Devices</a><a href="/video">Upload video</a><a href="/sor">Gemini</a></p>)HTML";

// The phone browser converts the video to 426x240 15 fps MJPEG and uploads it
const char PAGE_VIDEO[] PROGMEM = R"HTML(<h2>Upload video</h2>
<p>Pick a video. Your phone converts and sends it. Keep the screen on. No audio.</p>
<input type="file" id="f" accept="video/*"><button id="b">Convert and upload</button>
<progress id="p" value="0" max="1"></progress><div id="s"></div>
<video id="v" muted playsinline preload="auto" style="width:1px;height:1px;opacity:0"></video>
<script>
b.onclick=async()=>{const file=f.files[0];if(!file)return;b.disabled=true;
try{v.src=URL.createObjectURL(file);
await new Promise((r,j)=>{v.onloadeddata=r;v.onerror=()=>j(new Error('Cannot open video'));v.load()});
const c=document.createElement('canvas');c.width=426;c.height=240;const x=c.getContext('2d');
const k=Math.min(426/v.videoWidth,240/v.videoHeight),w=v.videoWidth*k,h=v.videoHeight*k;
const parts=[],n=Math.floor(Math.min(v.duration,180)*15);
for(let i=0;i<n;i++){await new Promise(r=>{v.onseeked=r;v.currentTime=i/15+0.001});
x.fillStyle='#000';x.fillRect(0,0,426,240);x.drawImage(v,(426-w)/2,(240-h)/2,w,h);
parts.push(await new Promise(r=>c.toBlob(r,'image/jpeg',0.6)));p.value=i/n;s.textContent='Converting '+(i+1)+'/'+n}
const d=new FormData();const ad=file.name.replace(/\.[^.]*$/,'').replace(/[^A-Za-z0-9_-]/g,'_').slice(0,30);
d.append('v',new Blob(parts),ad+'.mjpeg');s.textContent='Uploading...';
const q=new XMLHttpRequest();q.upload.onprogress=e=>p.value=e.loaded/e.total;
q.onload=()=>{s.textContent=q.responseText;b.disabled=false};q.onerror=()=>{s.textContent='Upload error';b.disabled=false};
q.open('POST','/upload');q.send(d)}catch(e){s.textContent=e.message;b.disabled=false}};
</script>)HTML";
