// SPDX-License-Identifier: Apache-2.0
// Offline tests for the shipped editor. Node.js 18+ built-ins, no USB or files written.
'use strict';
const fs=require('node:fs'),assert=require('node:assert/strict');
const path=require('node:path'), vm=require('node:vm');
const root=path.resolve(__dirname,'..');
const html=fs.readFileSync(path.join(root,'BadgeEditor.html'),'utf8');
assert(html.includes("connect-src 'none'") && html.includes("default-src 'none'"));
assert(!/fetch\(|localStorage|sessionStorage|XMLHttpRequest|navigator\.serial/.test(html));
const code=html.split('<script id="codec">')[1].split('</script>')[0];
const {qr,unpack,indexImage,fitRect}=new Function('require',code+';return {qr,unpack,indexImage,fitRect};')();
if(html.includes('<script id="ui">'))new Function(html.split('<script id="ui">')[1].split('</script>')[0]);
const samples=['日本語のテスト','Demo','https://example.org/hello?a=123','名札🤖です',
 '日本語の'.repeat(12),'あ'.repeat(50),'Z'.repeat(150),'A'.repeat(90),'A'.repeat(66),'A'.repeat(112),'名札\\nテスト'];
const fixtures=[];
samples.forEach((s,i)=>{
 let b=qr(s);assert.equal(b.length,58112);assert.deepEqual([...b.slice(0,4)],[255,255,0,0]);
 const p=b.slice(512);assert(p.some(v=>v===1));assert(p.every(v=>v<=1));
 for(let y=0;y<240;y++)for(let x=0;x<240;x++)if(x<16||y<16||x>=224||y>=224)assert.equal(p[y*240+x],0);
 fixtures.push(b);
});
for(const s of ['',' ','あ'.repeat(51),'A'.repeat(151)])assert.throws(()=>qr(s));
assert.throws(()=>unpack(new Uint8Array(58111)));
assert.deepEqual(fitRect(600,300,'contain',1,0,0),[0,60,240,120]);
assert.deepEqual(fitRect(600,300,'cover',1,0,0),[-120,0,480,240]);
const rgba=new Uint8ClampedArray(240*240*4);
rgba.set([255,0,0,255,0,255,0,255,0,0,255,255],0);
rgba.set([255,255,255,255],240*239*4);
let b=indexImage(rgba);assert.equal(b.length,58112);
for(let [i,v] of [[0,0xf800],[1,0x7e0],[2,0x1f],[3,0],[240*239,65535]]){
 const j=b[512+i]*2;assert.equal(b[j]+256*b[j+1],v);
}
assert.deepEqual([...unpack(b).slice(0,12)],[...rgba.slice(0,12)]);
for(let i=0;i<240*240;i++)rgba.set([i%240,i/240,i*7%256,255],i*4);
let c=indexImage(rgba);assert.equal(c.length,58112);assert(new Set(c.slice(512)).size>240);assert.deepEqual(indexImage(rgba),c);
console.log('Format, geometry, adaptive RGB565, invalid inputs, quiet zones: PASS');

// Exact-grid QR decoder for tests only. Any parity error fails.
function readRaster(isBlack, offset, unit,n) {
 const rows=Array.from({length:n},()=>[]);
 for(let y=-4;y<n+4;y++)for(let x=-4;x<n+4;x++){
  let b=+isBlack(offset+x*unit,offset+y*unit);
  for(let j=0;j<unit;j++)for(let i=0;i<unit;i++){
    assert.equal(+isBlack(offset+x*unit+i,offset+y*unit+j),b,'nonintegral or mixed QR module');
  }
  if(x<0||y<0||x>=n||y>=n)assert.equal(b,0,'missing white quiet area');else rows[y][x]=b;
 }
 const ver=(n-17)/4;assert(Number.isInteger(ver)&&ver>=1&&ver<=8);
 let fmt=0,other=0;
 for(let i=0;i<15;i++){
  fmt |= (i<6?rows[i][8]:i<8?rows[i+1][8]:i===8?rows[8][7]:rows[8][14-i])<<i;
  other |= (i<8?rows[8][n-1-i]:rows[n-15+i][8])<<i;
 }
 assert.equal(fmt,other);
 const raw=fmt^0x5412, mask=raw>>10&7,ecc=raw>>13;
 let r=raw;
 for(let t=14;t>=10;t--)if(r>>t&1)r^=0x537<<(t-10);
 assert.equal(r,0);
 const ap=[[],[],[6,18],[6,22],[6,26],[6,30],[6,34],[6,22,38],[6,24,42]][ver];
 const data=[];
 function reserved(x,y){
  if(x===6||y===6||x<9&&y<9||x<9&&y>=n-8||x>=n-8&&y<9)return true;
  if(ver>=7&&(x<6&&y>=n-11||y<6&&x>=n-11))return true;
  for(let ax of ap)for(let ay of ap){
   if(ax===6&&(ay===6||ay===n-7)||ax===n-7&&ay===6)continue;
   if(Math.abs(x-ax)<=2&&Math.abs(y-ay)<=2)return true;
  }
  return false;
 }
 let asc=true;
 for(let col=n-1;col>0;col-=2){
  if(col===6)col--;
  for(let i=0;i<n;i++)for(let k=0;k<2;k++){
   const x=col-k,y=asc?n-1-i:i;
   if(reserved(x,y))continue;
   const a=x*y%2,b=x*y%3;
   const m=[(x+y)%2,y%2,x%3,(x+y)%3,(Math.floor(y/2)+Math.floor(x/3))%2,a+b,(a+b)%2,((x+y)%2+b)%2][mask]===0;
   data.push(rows[y][x]^Number(m));
  }
  asc=!asc;
 }
 const words=[];
 for(let k=0;k+7<data.length;k+=8)words.push(parseInt(data.slice(k,k+8).join(''),2));
 const spec=ecc===0?[[0,0],[1,10],[1,16],[1,26],[2,18],[2,24],[4,16],[4,18],[4,22]][ver]:
            ver===5?[[2,24],[1,26],[4,22],[4,18]][ecc]:null;
 assert(spec,'unexpected QR error correction profile');
 const [count,ec]=spec,short=Math.floor(words.length/count),nShort=count-words.length%count;
 const blocks=Array.from({length:count},(_,k)=>new Array(short+(k>=nShort)));
 let pos=0;
 for(let k=0;k<=short-ec;k++)for(let b of blocks)if(k<b.length-ec)b[k]=words[pos++];
 for(let i=0;i<ec;i++)for(let b of blocks)b[b.length-ec+i]=words[pos++];
 assert.equal(pos,words.length);
 function gf(x,y){let z=0;for(;y;y>>=1){if(y&1)z^=x;x=(x<<1)^((x&128)?0x11d:0)}return z}
 for(const b of blocks){
  let a=1;
  for(let i=0;i<ec;i++){let v=0;for(const byte of b)v=gf(v,a)^byte;assert.equal(v,0,'QR check symbols');a=gf(a,2)}
 }
 const msg=blocks.flatMap(b=>b.slice(0,b.length-ec)).map(b=>b.toString(2).padStart(8,'0')).join('');
 pos=0;
 function take(n){let v=parseInt(msg.slice(pos,pos+n),2);pos+=n;assert(pos<=msg.length);return v}
 let result='';
 while(pos+4<=msg.length){
  const mode=take(4);if(mode===0)break;
  if(mode===7){assert.equal(take(8),26);continue}
  if(mode===4){
   const len=take(8),arr=Uint8Array.from({length:len},()=>take(8));
   result+=new TextDecoder('utf-8',{fatal:true}).decode(arr);
  }else if(mode===2){
   const table='0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:';
   for(let k=take(9);k>0;k-=2){
    let v=take(k===1?6:11);
    if(k>1)result+=table[Math.floor(v/45)];result+=table[v%45];
   }
  }else if(mode===1){
   for(let k=take(10);k>0;k-=3){const m=Math.min(3,k);result+=String(take([0,4,7,10][m])).padStart(m,'0')}
  }else throw Error('unexpected QR mode '+mode);
 }
 assert(result.length);
 return result;
}

samples.forEach((s,i)=>{
 const b=fixtures[i];
 const at=(x,y)=>{let j=2*b[512+y*240+x];return b[j]+b[j+1]*256===0};
 let n,offset,unit;
 offset=0;while(offset<120&&!at(offset,offset))offset++;assert(offset<120);let j=offset;while(at(j,offset))j++;unit=(j-offset)/7;n=Math.floor((240-2*offset)/unit);
 assert(readRaster(at,offset,unit,n)===s);

});
console.log('QR round-trip with independent decoder and parity checks:', samples.length, 'PASS');
// Check the built-in resource layout without printing its QR content.
{
 const header=fs.readFileSync(path.join(root,'source','avatar','badge_data.h'),'utf8');
 const rgb=header.match(/0x[\dA-F]{4}/gi);
 assert.equal(rgb.length,65536);
 const modules=header.split('link_modules[45*45] = {')[1].match(/[01]/g).map(Number);
 assert.equal(modules.length,2025);
 const content=readRaster((x,y)=>modules[Math.floor((y-75)/7)*45+Math.floor((x-75)/7)],75+28,7,37);
 assert.equal(content,'https://example.org/');
 console.log('Embedded image byte count, QR grid and parity checks: PASS');
}

// Exercise the UI using in-memory controls and exports.
assert(!/<script\s[^>]*src=|\s(?:href|src)=["']https?:|fetch\(/.test(html));
const ids={},downloads=[],blobs=new Map();
let frame=null;
class PixelData{ constructor(data,w,h){this.data=data;this.width=w;this.height=h} }
class Element{
 constructor(tag){this.tag=tag;this.children=[];this.classList={toggle(){}};this.value='';this.events={};this.rgba=new Uint8ClampedArray(240*240*4)}
 append(...nodes){this.children.push(...nodes)}
 remove(){}
 addEventListener(n,f){this.events[n]=f}
 setAttribute(k,v){this[k]=v}
 click(){if(this.tag==='a'){downloads.push([this.download,blobs.get(this.href)]);return}if(!this.disabled)(this.onclick||this.events.click)()}
 getContext(){const el=this;return {
  clearRect(){el.rgba.fill(0)},putImageData(d){el.rgba.set(d.data)},getImageData(){return {data:el.rgba}},
  drawImage(c){el.rgba.set(c.rgba)},fillRect(){el.rgba.fill(255)}
 }}
}
for(const m of html.matchAll(/<([a-z]+)[^<>]*?\bid="([\w]+)"/g))ids[m[2]]=new Element(m[1]);
const doc={getElementById:id=>{assert(ids[id],id);return ids[id]},createElement:tag=>new Element(tag),body:new Element('body')};
const env=vm.createContext({document:doc,ImageData:PixelData,TextEncoder,Blob,Uint8Array,Uint8ClampedArray,
 URL:{createObjectURL(b){let k='blob:local/'+blobs.size;blobs.set(k,b);return k},revokeObjectURL(){}},
 setTimeout(){},requestAnimationFrame(f){frame=f;return 1},cancelAnimationFrame(){frame=null}});
for(const id of ['codec','ui'])vm.runInContext(html.split('<script id="'+id+'">')[1].split('</script>')[0],env);
function type(id,s){
 const el=ids[id];el.value=s;el.oninput({target:el});
 const f=frame;frame=null;if(f)f();
}
async function upload(name,buf){
 const file={name,size:buf.length,arrayBuffer:async()=>buf};
 ids.file.files=[file];await ids.file.onchange({target:ids.file});
}
(async()=>{
 const slots=ids.slots.children;
 assert.equal(slots.length,3);assert(ids.export.disabled);
 ids.code.click();type('text','日本語のテスト');assert(!ids.export.disabled);
 ids.export.click();assert.equal(downloads[0][0],'badge-1.bin');
 const bytes=Buffer.from(await downloads[0][1].arrayBuffer());
 assert.equal(bytes.length,58112);assert(bytes.equals(fixtures[0]));
 slots[1].click();assert(ids.export.disabled);ids.code.click();type('text','あ'.repeat(51));assert(ids.export.disabled);
 assert.equal(ids.text['aria-invalid'],'true');type('text','Demo');ids.export.click();assert.equal(downloads[1][0],'badge-2.bin');
 slots[0].click();assert.equal(ids.text.value,'日本語のテスト');assert(!ids.export.disabled);
 slots[2].click();await upload('bad.bin',bytes.slice(1));assert(ids.export.disabled);
 await upload('badge-1.bin',bytes);assert(!ids.export.disabled);
 assert.deepEqual(ids.screen.rgba,slots[0].children[0].rgba);
 ids.export.click();assert.equal(downloads[2][0],'badge-3.bin');
 ids.code.click();type('text','');assert(ids.export.disabled);ids.photo.click();assert(!ids.export.disabled);
 type('dx','41');type('zoom','171');slots[1].click();slots[2].click();assert.equal(Number(ids.dx.value),41);assert.equal(Number(ids.zoom.value),171);
 ids.reset.click();assert.equal(Number(ids.dx.value),0);assert.equal(Number(ids.zoom.value),100);
 console.log('Standalone UI logic, 3 independent slots, bounds, recovery, filenames and export: PASS');
})().catch(e=>{console.error(e);process.exitCode=1});
