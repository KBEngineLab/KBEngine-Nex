
import { GetEntityScript } from "./ExportEntity";
import { Method } from "./Method";
import type { MemoryStream } from "./MemoryStream";
import { Property } from "./Property";

// 脚本模块描述结构
export class ScriptModule {
  name: string = '';
  usePropertyDescrAlias: boolean = true;
  useMethodDescrAlias: boolean = true;
  idmethods: { [key: number]: Method } = {};
  idbaseMethods: { [key: number]: Method } = {};
  idcellMethods: { [key: number]: Method } = {};
  idpropertys: { [key: number]: Property } = {};
  propertys: { [key: string]: Property } = {};
  methods: { [key: string]: any } = {};
  baseMethods: { [key: string]: Method } = {};
  cellMethods: { [key: string]: Method } = {};
  script?: any;

  constructor(name: string) {
    this.name = name;
    this.script = GetEntityScript(name);
  }

  readPropertyID(stream: MemoryStream): number {
    return this.usePropertyDescrAlias ? stream.ReadUint8() : stream.ReadUint16();
  }

  readMethodID(stream: MemoryStream): number {
    return this.useMethodDescrAlias ? stream.ReadUint8() : stream.ReadUint16();
  }

}
