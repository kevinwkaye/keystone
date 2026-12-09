// Phone check (0.7.9): the Updates page behind Rig's tile redraws its progress bar as the
// download moves, without a tap. Since 0.6.23 it only moved when you tapped Check again.
// Run from android/app/src/main/assets: node ../../../../tests/update_sim.js
const vm=require("vm"), fs=require("fs");
const el=()=>{const o={classList:{add(){},remove(){},toggle(){},contains(){return false}},style:{},dataset:{},setAttribute(){},getAttribute(){return null},addEventListener(){},removeEventListener(){},appendChild(){},querySelector(){return null},querySelectorAll(){return []},closest(){return null},focus(){},scrollTo(){},remove(){},insertAdjacentHTML(){},blur(){},click(){},getBoundingClientRect(){return{top:0,left:0,width:0,height:0}},textContent:""};
  let h=""; Object.defineProperty(o,"innerHTML",{get(){return h},set(v){h=v}}); return o;};
const app=el();
const ctx={console,setTimeout:()=>0,clearTimeout(){},setInterval:()=>0,clearInterval(){},Date,Math,JSON,
 Audio:function(){return{play(){return Promise.resolve()},pause(){},addEventListener(){}}},
 navigator:{userAgent:"x",vibrate(){}},location:{search:"",hash:"",href:"x",reload(){}},localStorage:{getItem(){return null},setItem(){},removeItem(){}},sessionStorage:{getItem(){return null},setItem(){}},
 KeystoneNative:{send:()=>true,setOrientation(){},isConnected:()=>true,reportStatus:()=>"null",version:()=>"0.7.8",updateCheck(){},updateFirmware(){},updateApp(){}},
 document:{body:el(),documentElement:el(),getElementById:(id)=>id==="app"?app:el(),createElement:()=>el(),addEventListener(){},querySelector:()=>el(),querySelectorAll:()=>[],activeElement:null,hidden:false},
 innerHeight:844,innerWidth:400,scrollY:0,scrollTo(){},addEventListener(){},requestAnimationFrame:()=>0,matchMedia:()=>({matches:false,addEventListener(){}}),performance:{now:()=>0}};
ctx.window=ctx; vm.createContext(ctx);
for (const f of ["defaults.js","demo.js","pedal-layouts.js","konsole.js","app.js"]) vm.runInContext(fs.readFileSync(f,"utf8"),ctx,{filename:f});
const KS=vm.runInContext("KS",ctx), S=KS.state;
S.link="connected"; S.screen="rigsub"; S.rigPage="updates";
KS.onUpdate({t:"latest",version:"0.7.9",assets:[{name:"keystone-0.7.9-linux-arm64.tar.gz",url:"x",size:1}]});
KS.refresh();
let fails=0;
for (const pct of [0, 37, 81]) {
  KS.onUpdate({t:"progress",what:"firmware",stage:"Downloading",pct});
  const shown = new RegExp("Downloading, " + pct + "%").test(app.innerHTML);
  console.log(`${pct}%: ${shown ? "shown" : "NOT shown"}`);
  if (!shown) fails++;
}
KS.onUpdate({t:"done",what:"firmware",version:"0.7.9"});
const done = /Installing 0\.7\.9/.test(app.innerHTML); console.log("done message:", done ? "shown" : "NOT shown"); if (!done) fails++;
console.log(fails ? "FAIL: the Updates page didn't follow the download" : "OK: the Updates page follows the download by itself");
process.exit(fails ? 1 : 0);
