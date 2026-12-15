// Phone check (0.7.6): runs the phone app's own scripts in a pretend page, feeds them the lines a
// real Keystone sends going from Kaleidoscope to Konsole (konsole_tests --phone-lines) and
// checks the phone opens Konsole. Run from android/app/src/main/assets: node ../../../../tests/phone_sim.js lines.txt
const vm=require("vm"), fs=require("fs");
const sent=[]; let orient=null; const results={};
const el=()=>{const o={classList:{add(){},remove(){},toggle(){},contains(){return false}},style:{},dataset:{},setAttribute(){},getAttribute(){return null},addEventListener(){},removeEventListener(){},appendChild(){},querySelector(){return null},querySelectorAll(){return []},closest(){return null},focus(){},scrollTo(){},remove(){},insertAdjacentHTML(){},blur(){},click(){},getBoundingClientRect(){return{top:0,left:0,width:0,height:0}},textContent:""};
  let h=""; Object.defineProperty(o,"innerHTML",{get(){return h},set(v){h=v}}); return o;};
const app=el(), body=el();
const bodyClasses=new Set(); body.classList={add(...c){c.forEach(x=>bodyClasses.add(x))},remove(...c){c.forEach(x=>bodyClasses.delete(x))},toggle(c,on){ if(on===undefined?!bodyClasses.has(c):on) bodyClasses.add(c); else bodyClasses.delete(c)},contains(c){return bodyClasses.has(c)}};
const ctx={console,setTimeout:(f)=>0,clearTimeout(){},setInterval:()=>0,clearInterval(){},Date,Math,JSON,
 Audio:function(){return{play(){return Promise.resolve()},pause(){},addEventListener(){}}},
 navigator:{userAgent:"x",vibrate(){}},location:{search:"",hash:"",href:"x",reload(){}},localStorage:{getItem(){return null},setItem(){},removeItem(){}},sessionStorage:{getItem(){return null},setItem(){}},
 KeystoneNative:{send:(l)=>{sent.push(l);return true},setOrientation:(o)=>{orient=o},isConnected:()=>true,reportStatus:()=>"null"},
 document:{body,documentElement:el(),getElementById:(id)=>id==="app"?app:el(),createElement:()=>el(),addEventListener(){},querySelector:()=>el(),querySelectorAll:()=>[],hidden:false},
 innerHeight:400,innerWidth:844,scrollY:0,scrollTo(){},addEventListener(){},requestAnimationFrame:(f)=>0,matchMedia:()=>({matches:false,addEventListener(){}}),performance:{now:()=>0}};
ctx.window=ctx; vm.createContext(ctx);
for (const f of ["defaults.js","demo.js","pedal-layouts.js","konsole.js","app.js"]) vm.runInContext(fs.readFileSync(f,"utf8"),ctx,{filename:f});
const KS=vm.runInContext("KS",ctx);
KS.state.link="connected";
const lines=fs.readFileSync(process.argv[2],"utf8").split("\n");
let phase="kal";
for (const l of lines){ if(!l) continue; if(l==="---"){ report(); phase="kon"; continue;} KS.onMessage(l); }
report();
function report(){ KS.refresh(); const S=KS.state; const t=(app.innerHTML.match(/class="title">([^<]*)/)||[])[1]; results[phase]={konOn:!!S.konOn,body:[...bodyClasses],orient,sent:sent.slice()}; console.log(`[${phase}] konOn=${!!S.konOn} rig=${S.rig} kal=${!!(S.kal&&S.kal.on)} body=${[...bodyClasses].join(",")} orient=${orient} title=${t||"-"} konsoleScreen=${/k-screen|Please rotate|KONSOLE/i.test(app.innerHTML)} sent=${sent.slice(-3).join(" | ")}`); }
KS.refresh();
const h=vm.runInContext('document.getElementById("app").innerHTML',ctx);
console.log("grid shows preset:", /WALL OF LIGHT/i.test(h), "| blocks:", (h.match(/Hum filter|Muff|Hall|Freeze/g)||[]).slice(0,6).join(","), "| rotate prompt:", /rotate/i.test(h), "| length", h.length);
ctx.innerHeight=844; ctx.innerWidth=400; KS.refresh();
console.log("upright:", /Please rotate/i.test(vm.runInContext('document.getElementById("app").innerHTML',ctx)));

// the block editor (0.7.13): every control a block has is a dial on its page, for every block in the preset
ctx.innerHeight=400; ctx.innerWidth=844; KS.refresh();
const kon=lines.filter(l=>l.includes('"konState"')).map(l=>JSON.parse(l)).pop(), cat=lines.filter(l=>l.includes('"konCatalogue"')).map(l=>JSON.parse(l)).pop();
let dials=true;
for (const b of kon.blocks){
  vm.runInContext("KON",ctx).click({dataset:{kblock:b.uid},getAttribute(){return null}}); KS.refresh();
  const page=app.innerHTML, want=cat.blocks.find(d=>d.type===b.type).params.length, got=(page.match(/data-kknob=/g)||[]).length, strip=(page.match(/class="k-ch[ "]/g)||[]).length;
  if (got!==want || strip!==kon.blocks.length){ dials=false; console.log(`FAIL ${b.type}: ${got} dials for ${want} controls, ${strip} blocks along the top`); }
}
console.log("every control is a dial:", dials);

const ok = dials && results.kal && !results.kal.konOn && results.kal.body.includes("kal")
  && results.kon && results.kon.konOn && results.kon.body.includes("konsole") && results.kon.orient === "sensor"
  && results.kon.sent.some(l => l.includes('"op":"state"')) && /WALL OF LIGHT/i.test(h);
console.log(ok ? "OK: the phone follows Keystone from Kaleidoscope into Konsole" : "FAIL: the phone didn't follow Keystone into Konsole");
process.exit(ok ? 0 : 1);
