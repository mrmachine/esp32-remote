function hidReportSize(descriptor,reportId){
 const hex=String(descriptor||'').replace(/\s/g,'');
 if(!hex||hex.length%2||!/^[0-9a-f]+$/i.test(hex))return 0;
 const bytes=hex.match(/../g).map(value=>parseInt(value,16)),stack=[];
 let globals={size:0,count:0,id:0},bits=0;
 for(let offset=0;offset<bytes.length;){
  const prefix=bytes[offset++];
  if(prefix===254){if(bytes.length-offset<2)return 0;const length=bytes[offset];offset+=2;if(bytes.length-offset<length)return 0;offset+=length;continue}
  const length=(prefix&3)===3?4:prefix&3;
  if(bytes.length-offset<length)return 0;
  let value=0;for(let index=0;index<length;index++)value+=bytes[offset++]*2**(index*8);
  switch(prefix&252){
   case 116:globals.size=value;break;
   case 148:globals.count=value;break;
   case 132:if(!value||value>255)return 0;globals.id=value;break;
   case 164:if(stack.length===8)return 0;stack.push({...globals});break;
   case 180:if(!stack.length)return 0;globals=stack.pop();break;
   case 128:if(globals.id!==Number(reportId))break;if(!globals.size||!globals.count||globals.size>512||globals.count>512||globals.size*globals.count>512-bits)return 0;bits+=globals.size*globals.count;break;
  }
 }
 return stack.length?0:Math.ceil(bits/8);
}
function hidReportData(data,descriptor,reportId){const value=String(data||'').replace(/\s/g,'').toUpperCase(),length=hidReportSize(descriptor,reportId)*2;return length>0&&value.length>=length?value.slice(0,length):value}
