import test from 'node:test';
import assert from 'node:assert/strict';
import { powerAxis, powerSegments } from '../src/services/chartScale.js';
test('5 V prototype graph adjusts to sub-watt measurements',()=>{
  for(const [peak,max] of [[0,.05],[.03,.05],[.262,.4],[.564,.8],[.826,1],[1.5,2]]){
    const a=powerAxis([{watts:peak}],true);assert.equal(a.max,max);
    assert.ok(a.max>=peak);assert.ok(a.ticks.every((v,i)=>i===0||v>a.ticks[i-1]));
    assert.equal(new Set(a.ticks.map(v=>v.toFixed(a.decimals))).size,a.ticks.length);
  }
});
test('measured spikes are not clipped and old peaks can leave the window',()=>{
  const a=powerAxis([{watts:.3},{watts:5.2}],true);assert.ok(a.max>=5.2);
  assert.equal(powerAxis([{watts:.3}],true).max,.4);
});
test('invalid readings do not distort the scale; simulation has separate floor',()=>{
  assert.equal(powerAxis([{watts:null},{watts:NaN},{watts:-1}],true).max,.05);
  assert.equal(powerAxis([],false).max,1);
  assert.ok(powerAxis([{watts:30}],false).max>=30);
});
test('invalid samples and timestamp gaps split plotted lines',()=>{
  const s=powerSegments([{ts:0,watts:.3},{ts:1000,watts:.4},{ts:2000,watts:null},{ts:3000,watts:.2},{ts:12000,watts:.3}]);
  assert.deepEqual(s.map(x=>x.length),[2,1,1]);
});
