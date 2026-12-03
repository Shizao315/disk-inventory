const {chromium} = require('playwright');
const fs=require('fs'),path=require('path'),assert=require('assert'),{pathToFileURL,fileURLToPath}=require('url');
(async()=>{
 const root=path.resolve(__dirname,'..');
 const reportIndex=process.argv.indexOf('--report-dir');
 const out=reportIndex<0?path.join(root,'test-output'):path.resolve(process.argv[reportIndex+1]);
 const browser=await chromium.launch({channel:'msedge',headless:true});
 try{
  const page=await browser.newPage({viewport:{width:1366,height:768}}),errors=[],external=[];
  page.on('pageerror',e=>errors.push(e.message));
  page.on('request',r=>{if(/^https?:/.test(r.url()))external.push(r.url());});
  let report=path.join(out,'scan-visible.html');
  const replay=process.argv.includes('--template-replay');
  if(replay){const previous=fs.readFileSync(report,'utf8'),match=previous.match(/<script id="scan-data" type="application\/json">([\s\S]*?)<\/script>/);assert(match,'Previous scan payload missing');report=path.join(out,'final-template-replay.html');fs.writeFileSync(report,fs.readFileSync(path.join(root,'src/report-template.html'),'utf8').replace('<!--DISK_DATA-->',()=>match[1]));}
  await page.goto(pathToFileURL(report).href);
  await page.waitForFunction(()=>document.getElementById('loading').hidden);
  const sourceVersion=await page.locator('#scan-data').evaluate(el=>JSON.parse(el.textContent).version);
  for(const prefix of ['size','folder']){
   const viewport=page.locator('#'+prefix+'-vport');
   const metrics=await viewport.evaluate(el=>({
    left:el.getBoundingClientRect().left+el.clientLeft,width:el.clientWidth,
    scrollWidth:el.scrollWidth,scrollLeft:el.scrollLeft,bar:getComputedStyle(el,'::-webkit-scrollbar').width
   }));
   assert.equal(metrics.bar,'24px');
   assert.equal(metrics.scrollLeft,0);
   assert(metrics.scrollWidth<=metrics.width+1,prefix+' list overflows the split panel');
   const row=viewport.locator('.row:not(.directory)').first();
   for(const item of [row.locator('.filename'),row.locator('.parent-path'),row.locator('.size'),
                      row.getByRole('button',{name:'复制类型'}),row.locator('.reveal')]){
    const bounds=await item.boundingBox();
    assert(bounds && bounds.width>0 && bounds.x>=metrics.left-1 && bounds.x+bounds.width<=metrics.left+metrics.width+1,
           prefix+' split cell is outside the visible table');
   }
   if(prefix==='size'){
    const name=await row.locator('.filename').boundingBox();
    const parentDir=await row.locator('.parent-path').boundingBox();
    assert(parentDir.y>=name.y+name.height-1,'Parent directory should appear on the second line');
    const locate=await row.locator('.locate').boundingBox();
    assert(locate && locate.x>=metrics.left-1 && locate.x+locate.width<=metrics.left+metrics.width+1,
           'Locate action requires horizontal scrolling');
   }
  }
  await page.evaluate(()=>{window.copied=[];window.revealed=[];window.diskInventoryHost={copyText:(text,callback)=>{window.copied.push(text);callback(true);},revealPath:(text,callback)=>{window.revealed.push(text);callback(true);},directorySelected:()=>{}};});
  await page.locator('#size-vrows .filename').first().click();
  assert.equal(await page.evaluate(()=>window.copied.at(-1)),'large-sparse.bin');
  await page.locator('#size-vrows .parent-path').first().click();
  assert((await page.evaluate(()=>window.copied.at(-1))).endsWith('large-sparse.bin'));
  assert(await page.locator('#size-copy').isEnabled());
  for(const term of ['zero','no-match-disk-inventory-abcdef']){
   const previousPath=await page.locator('#size-selection').innerText();
   await page.locator('#filter').fill(term);
   await page.locator('#run-search').click();
   assert.equal(await page.locator('#size-vrows .row').count(),term==='zero'?1:0);
   assert(await page.locator('#size-copy').isDisabled(),'A filtered-out selection is still copyable');
   assert.notEqual(await page.locator('#size-selection').innerText(),previousPath);
   const copyCount=await page.evaluate(()=>window.copied.length);
   await page.locator('#size-copy').evaluate(el=>el.click());
   assert.equal(await page.evaluate(()=>window.copied.length),copyCount);
   if(term==='zero'){
    await page.locator('#size-vrows .filename').click();
    assert(await page.locator('#size-copy').isEnabled());
   }
  }
  await page.locator('#clear-filter').click();
  await page.getByRole('button',{name:'双栏',exact:true}).click();
  await page.locator('#size-vrows .reveal').first().click();
  assert((await page.evaluate(()=>window.revealed.at(-1))).endsWith('large-sparse.bin'));
  await page.evaluate(()=>{delete window.diskInventoryHost;});
  await page.locator('#size-vrows .reveal').first().click();
  assert(await page.locator('#location-dialog').isVisible());
  assert((await page.locator('#open-folder').getAttribute('href')).startsWith('file:///'));
  await page.locator('#location-close').click();
  await page.locator('#size-vport').evaluate(el=>{el.scrollLeft=0;});
  assert.equal(await page.locator('#file-count').innerText(),'6');
  assert((await page.locator('#size-vrows .filename').first().innerText()).includes('large-sparse.bin'));
  await page.locator('#sort-size').click();
  assert.equal(await page.locator('#size-vrows .filename').first().innerText(),'zero');
  await page.locator('#sort-size').click();
  await page.getByRole('button',{name:'大小排序',exact:true}).click();
  assert.equal(await page.locator('body').getAttribute('data-mode'),'size');
  await page.locator('#size-vrows .row').filter({hasText:"中文&'记录.bin"}).getByRole('button',{name:'定位目录'}).click();
  assert.equal(await page.locator('body').getAttribute('data-mode'),'explorer');
  assert((await page.locator('#address').inputValue()).endsWith('资料'));
  assert((await page.locator('#folder-vrows .selected').innerText()).includes("中文&'记录.bin"));
  await page.locator('#up').click();
  const nested=page.locator('#folder-vrows .row').filter({has:page.locator('.filename',{hasText:"中文&'记录.bin"})});
  assert((await nested.locator('.path').innerText()).endsWith("\\资料\\中文&'记录.bin"));
  assert.equal(await nested.locator('.size').innerText(),'1 KiB');
  assert.equal(await nested.getByRole('button',{name:'复制类型'}).innerText(),'BIN');
  await page.locator('#include-descendants').uncheck();
  assert.equal(await nested.count(),0);
  await page.locator('#include-descendants').check();
  assert.equal(await nested.count(),1);
  await page.locator('#folder-vrows .row').filter({hasText:'empty'}).dblclick();
  assert((await page.locator('#folder-vrows').innerText()).includes('没有已扫描的条目'));
  await page.locator('#back').click();await page.locator('#forward').click();
  assert((await page.locator('#address').inputValue()).endsWith('empty'));
  await page.getByRole('button',{name:'双栏',exact:true}).click();
  assert.equal(await page.locator('body').getAttribute('data-mode'),'split');
  await page.locator('#filter').fill('large-sparse');
  await page.waitForFunction(()=>document.getElementById('size-page').textContent.includes('/ 1'));
  assert.equal(await page.locator('#size-vrows .row').count(),1);
  await page.locator('#size-vrows .row').dblclick();
  assert(await page.locator('#file-dialog').isVisible());
  const fixture=JSON.parse(fs.readFileSync(path.join(out,'fixture-info.json'),'utf8'));
  assert.equal(fileURLToPath(await page.locator('#open-file').getAttribute('href')),path.join(fixture.root,'large-sparse.bin'));
  await page.locator('#dialog-close').click();await page.locator('#clear-filter').click();await page.locator('#up').click();
  await page.screenshot({path:path.join(out,'report-desktop.png'),fullPage:true});
  assert.deepEqual(errors,[]);assert.deepEqual(external,[]);
  // Test virtualization and pagination with a larger synthetic report. All
  // records must remain reachable, while only visible rows exist in the DOM.
  const template=fs.readFileSync(path.join(root,'src/report-template.html'),'utf8');
  const nodes=[[-1,'C:\\Synthetic',true,String(12000*12001/2),null,null,16,'ok',0,true]];
  for(let i=0;i<12001;i++)nodes.push([0,'item-'+i+'.bin',false,String(i),null,null,0,'ok',0,true]);
  const payload={version:'synthetic-test',started:'2026-11-08T00:00:00Z',finished:'2026-11-08T00:00:01Z',seconds:1,hidden:false,cancelled:false,errors:0,skipped:0,hiddenSkipped:0,engines:['Synthetic test'],notes:[],nodes};
  const large=path.join(out,'synthetic-12001.html');fs.writeFileSync(large,template.replace('<!--DISK_DATA-->',()=>JSON.stringify(payload).replace(/</g,'\\u003c')));
  await page.goto(pathToFileURL(large).href);await page.waitForFunction(()=>document.getElementById('loading').hidden);
  assert((await page.locator('#size-vrows .row').count())<50);
  assert((await page.locator('#size-page').innerText()).includes('12,001'));
  await page.locator('#size-next').click();await page.locator('#size-next').click();
  assert((await page.locator('#size-page').innerText()).includes('10,001'));
  await page.locator('#size-vport').evaluate(el=>{el.scrollTop=el.scrollHeight;});
  await page.waitForTimeout(100);
  assert((await page.locator('#size-vrows .row').last().innerText()).includes('item-0.bin'));
  await page.locator('#filter').fill('item-6000.bin');
  await page.locator('#run-search').click();
  await page.locator('#size-vrows .locate').click();
  assert((await page.locator('#folder-page').innerText()).includes('5,001'));
  assert.equal(await page.locator('#folder-vrows .selected .filename').innerText(),'item-6000.bin');
  await page.locator('#clear-filter').click();
  // The desktop host supplies one fresh directory, never a repeated full scan.
  // Check deletion/addition/metadata changes, totals and immutable report JSON.
  const rawBefore=await page.locator('#scan-data').textContent();
  await page.evaluate(()=>window.diskInventory.applyDirectorySnapshot({directory:'C:\\Synthetic',error:null,entries:[[-1,'item-0.bin',false,'90000',null,null,0,'ok',0,true],[-1,'new.bin',false,'7',null,null,0,'ok',0,true]]}));
  assert.equal(await page.locator('#file-count').innerText(),'2');
  assert.equal(await page.locator('#size-vrows .filename').first().innerText(),'item-0.bin');
  assert(await page.locator('#size-copy').isDisabled());
  assert.equal(await page.locator('#scan-data').textContent(),rawBefore);
  await page.evaluate(()=>window.diskInventory.applyDirectorySnapshot({directory:'C:\\Synthetic',error:'Access denied',entries:[]}));
  assert.equal(await page.locator('#file-count').innerText(),'2');
  await page.evaluate(()=>window.diskInventory.applyDirectorySnapshot({directory:'C:\\SomeOtherFolder',error:null,entries:[]}));
  assert.equal(await page.locator('#file-count').innerText(),'2');
  assert((await page.locator('#session-state').innerText()).includes('原始 HTML 保持不变'));
  await page.evaluate(()=>window.diskInventory.applyDirectorySnapshot({directory:'C:\\Synthetic',error:null,entries:Array.from({length:20001},(_,i)=>[-1,'overflow-'+i,false,'1',null,null,0,'ok',0,true])}));
  assert.equal(await page.locator('#file-count').innerText(),'2');
  assert((await page.locator('#toast').innerText()).includes('达到上限'));
  // A large folder made of many tiny files must stay large even when the
  // large-file filter matches nothing. Parent totals include deep descendants.
  const MiB=1024*1024,smallTotal=6000*1024,mixedTotal=20*MiB+2048+512;
  const folderNodes=[[-1,'C:\\Folder Rank',true,String(smallTotal+mixedTotal+37),null,null,16,'ok',0,false],[0,'ManySmall',true,String(smallTotal),null,null,16,'ok',0,true],[0,'Mixed',true,String(mixedTotal),null,null,16,'ok',0,true],[2,'Deep',true,String(20*MiB+2048),null,null,16,'ok',0,true],
   // Earlier native reports could mark unreadable leaves complete.
   [0,'Unreadable',true,'0',null,null,16,'unreadable',5,true],
   [0,'Empty',true,'0',null,null,16,'ok',0,true],
   [0,'Partial',true,'37',null,null,16,'enumeration_incomplete',5,false],
   [6,'known-entry.bin',false,'37',null,null,0,'ok',0,true]];
  for(let i=0;i<6000;i++)folderNodes.push([1,'small-'+i+'.bin',false,'1024',null,null,0,'ok',0,true]);
  folderNodes.push([3,'keep-big.bin',false,String(20*MiB),null,null,0,'ok',0,true],[3,'tiny.txt',false,'2048',null,null,0,'ok',0,true],[2,'keep-note.txt',false,'512',null,null,0,'ok',0,true]);
  const folderPayload={...payload,version:'folder-ranking-test',errors:1,nodes:folderNodes};
  const foldersReport=path.join(out,'synthetic-folder-ranking.html');fs.writeFileSync(foldersReport,template.replace('<!--DISK_DATA-->',()=>JSON.stringify(folderPayload)));
  await page.goto(pathToFileURL(foldersReport).href);await page.waitForFunction(()=>document.getElementById('loading').hidden);
  await page.getByRole('button',{name:'目录浏览',exact:true}).click();
  assert((await page.locator('#folder-scope-count').innerText()).includes('6,004'));
  async function checkDirectorySizes(prefix,sizeCell){
   for(const [id,label] of [[4,'大小未知'],[5,'0 B'],[6,'37 B（已知小计）']]){
    assert.equal(await page.locator('#'+prefix+'-vrows .row[data-id="'+id+'"] '+sizeCell).innerText(),label);
   }
  }
  await checkDirectorySizes('folder','.size');
  assert((await page.locator('#folder-vrows .row').count())<50);
  await page.locator('#folder-next').click();
  assert((await page.locator('#folder-page').innerText()).includes('5,001'));
  await page.locator('#filter').fill('path:Mixed KEEP *.bin');
  await page.waitForFunction(()=>document.body.dataset.mode==='split');
  assert.deepEqual(await page.locator('#size-vrows .filename').allTextContents(),['keep-big.bin']);
  assert((await page.locator('#folder-scope-count').innerText()).includes('6,004'));
  await page.locator('#filter').fill('"C:\\Folder Rank\\Mixed\\Deep\\" ext:TXT');
  await page.locator('#filter').press('Enter');
  assert.equal(await page.locator('body').getAttribute('data-mode'),'search');
  assert.deepEqual(await page.locator('#size-vrows .filename').allTextContents(),['tiny.txt']);
  await page.locator('#size-vrows .locate').click();
  assert((await page.locator('#address').inputValue()).endsWith('\\Mixed\\Deep'));
  assert.deepEqual(await page.locator('#folder-vrows .filename').allTextContents(),['keep-big.bin','tiny.txt']);
  assert.equal(await page.locator('#folder-vrows .selected .filename').innerText(),'tiny.txt');
  await page.locator('#clear-filter').click();
  await page.locator('#up').click();await page.locator('#up').click();
  await page.getByRole('button',{name:'文件夹大小排行',exact:true}).click();
  assert.equal(await page.locator('body').getAttribute('data-mode'),'folders');
  await checkDirectorySizes('dirrank','.total');
  assert.equal(await page.locator('#dirrank-vrows .filename').first().innerText(),'Mixed');
  const mixed=page.locator('#dirrank-vrows .row').filter({has:page.locator('.filename',{hasText:'Mixed'})});
  const many=page.locator('#dirrank-vrows .row').filter({has:page.locator('.filename',{hasText:'ManySmall'})});
  assert.equal(await mixed.getAttribute('data-total-bytes'),String(mixedTotal));
  assert.equal(await mixed.getAttribute('data-file-count'),'3');
  assert.equal(await many.getAttribute('data-file-count'),'6000');
  assert.equal(await many.getAttribute('data-total-bytes'),String(smallTotal));
  await page.locator('#min-size').selectOption(String(10*MiB));
  assert.equal(await mixed.getAttribute('data-matched-bytes'),String(20*MiB));
  assert.equal(await many.getAttribute('data-matched-bytes'),'0');
  assert.equal(await many.getAttribute('data-total-bytes'),String(smallTotal));
  assert.equal(await page.locator('#dirrank-vrows .row[data-id="4"] .total').innerText(),'大小未知');
  await page.locator('#filter').fill('tiny');
  await page.waitForFunction(()=>document.querySelector('#dirrank-vrows .row')?.dataset.matchedBytes==='0');
  assert.equal(await mixed.getAttribute('data-total-bytes'),String(mixedTotal));
  await page.locator('#clear-filter').click();
  assert.equal(await mixed.getAttribute('data-matched-bytes'),String(mixedTotal));
  await mixed.locator('.filename').dblclick();
  assert.equal(await page.locator('#dirrank-vrows .filename').first().innerText(),'Deep');
  assert((await page.locator('#directory-scope-path').innerText()).endsWith('Mixed'));
  await page.locator('#directory-up').click();
  await page.locator('#directory-scope').selectOption('all');
  await page.locator('#dirrank-vrows .row[data-id="1"]').evaluate(row=>row.click());
  assert(await page.locator('#dirrank-copy').isEnabled());
  await page.locator('#directory-depth').fill('2');
  assert.equal(await page.locator('#dirrank-vrows .row').count(),1);
  assert(await page.locator('#dirrank-copy').isDisabled());
  assert.equal(await page.locator('#dirrank-vrows .filename').innerText(),'Deep');
  assert((await page.locator('#directory-summary').innerText()).includes('不可直接相加'));
  await page.locator('#directory-depth').fill('');
  await page.locator('#directory-scope').selectOption('children');
  await page.locator('#min-size').selectOption(String(10*MiB));
  await page.screenshot({path:path.join(out,'folder-ranking.png'),fullPage:true});
  // Confirmed deletion must update both folder totals and the filtered sum.
  const bigId=folderNodes.findIndex(n=>n[1]==='keep-big.bin');
  await page.evaluate(id=>window.diskInventory.applyVerification({missing:[id],unknown:[],checked:1}),bigId);
  assert.equal(await mixed.getAttribute('data-total-bytes'),'2560');
  assert.equal(await mixed.getAttribute('data-matched-bytes'),'0');
  assert.equal(await mixed.getAttribute('data-file-count'),'2');
  assert.equal(await page.locator('#dirrank-vrows .filename').first().innerText(),'ManySmall');
  assert.deepEqual(errors,[]);assert.deepEqual(external,[]);
  fs.writeFileSync(path.join(out,'browser-results.json'),JSON.stringify({status:'PASS',scope:replay?'final HTML template replay with earlier real scan data':sourceVersion.includes('dev-python')?'Python source scanner-generated report':'native executable-generated report',source_version:sourceVersion,template_sha256:require('crypto').createHash('sha256').update(template).digest('hex'),browser:await browser.version(),externalRequests:external.length,pageErrors:errors,checks:['size numeric order','mode switching','locate directory','folder navigation/back/forward','global file search by name, path, extension, wildcard and combined terms','unfiltered recursive directory browsing and direct-only toggle','locate selected row beyond the first page','file details/local URL','12001-record virtualization and full pagination','click to copy','selection invalidation on filtering and deletion','1366px split layout with visible parent directory and locate action','known empty, unknown and partial directory sizes','native reveal bridge/offline fallback','24px scrollbars and reachable vertical scrolling','session deletion/addition/metadata and immutable report','failed/stale refresh preserves records','recursive folder ranking and 6000 small files','separate filtered file sum and unchanged folder total','folder drilldown/depth/overlap/partial markers','folder aggregates refresh after confirmed deletion']},null,2));
  console.log('Browser report checks: PASS');
 }finally{await browser.close();}
})().catch(e=>{console.error(e);process.exitCode=1;});
