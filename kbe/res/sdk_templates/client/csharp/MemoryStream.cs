namespace KBEngine
{
  	 
	using System; 
	using System.Net; 
	using System.Collections; 
	using System.Collections.Generic;
	using System.Text;
    using System.Threading; 
	using System.Runtime.InteropServices;
	
	/*
		二进制数据流模块
		能够将一些基本类型序列化(writeXXX)成二进制流同时也提供了反序列化(readXXX)等操作
	*/
	public class MemoryStream : ObjectPool<MemoryStream>
    {
    	public const int BUFFER_MAX = 1460 * 4;
    	
    	public int rpos = 0;
    	public int wpos = 0;
    	private byte[] datas_ = new byte[BUFFER_MAX]; 
    	
    	private static System.Text.ASCIIEncoding _converter = new System.Text.ASCIIEncoding();
    	
		[StructLayout(LayoutKind.Explicit, Size = 4)]
		struct PackFloatXType
		{
		    [FieldOffset(0)]
		    public float fv;

		    [FieldOffset(0)]
		    public UInt32 uv;

		    [FieldOffset(0)]
		    public Int32 iv;
		}

		
		public byte[] setBuffer(byte[] buffer)
		{
			byte[] outBuf = datas_;
			datas_ = buffer;
			return outBuf;
		}

		public void swap(MemoryStream stream)
		{
			int t_rpos = rpos;
			int t_wpos = wpos;
			rpos = stream.rpos;
			wpos = stream.wpos;
			stream.rpos = t_rpos;
			stream.wpos = t_wpos;

			datas_ = stream.setBuffer(datas_);
		}

		/// <summary>
		/// 把自己放回缓冲池
		/// </summary>
		public void reclaimObject()
		{
			clear();
			reclaimObject(this);
		}
		
		public byte[] data()
    	{
    		return datas_;
    	}
		
		public void setData(byte[] data)
		{
			datas_ = data;
		}
		
		//---------------------------------------------------------------------------------
		private int takeReadOffset(UInt32 size)
		{
			// 池化缓冲区可能比消息大，读取边界必须以本次消息的写入位置为准。
			if (rpos < 0 || rpos > wpos || size > (UInt32)(wpos - rpos))
				throw new System.IO.EndOfStreamException("KBE message ended before the requested field could be read.");

			int offset = rpos;
			rpos += (int)size;
			return offset;
		}

		public SByte readInt8()
		{
			return (SByte)datas_[takeReadOffset(1)];
		}
	
		public Int16 readInt16()
		{
			return BitConverter.ToInt16(datas_, takeReadOffset(2));
		}
			
		public Int32 readInt32()
		{
			return BitConverter.ToInt32(datas_, takeReadOffset(4));
		}
	
		public Int64 readInt64()
		{
			return BitConverter.ToInt64(datas_, takeReadOffset(8));
		}
		
		public Byte readUint8()
		{
			return datas_[takeReadOffset(1)];
		}
	
		public UInt16 readUint16()
		{
			return BitConverter.ToUInt16(datas_, takeReadOffset(2));
		}

		public UInt32 readUint32()
		{
			return BitConverter.ToUInt32(datas_, takeReadOffset(4));
		}
		
		public UInt64 readUint64()
		{
			return BitConverter.ToUInt64(datas_, takeReadOffset(8));
		}
		
		public float readFloat()
		{
			return BitConverter.ToSingle(datas_, takeReadOffset(4));
		}

		public double readDouble()
		{
			return BitConverter.ToDouble(datas_, takeReadOffset(8));
		}
		
		public string readString()
		{
			int offset = takeReadOffset(0);
			int terminator = Array.IndexOf(datas_, (byte)0, offset, wpos - offset);
			if (terminator < 0)
				throw new System.IO.EndOfStreamException("KBE message ended before the string terminator.");

			rpos = terminator + 1;
			return _converter.GetString(datas_, offset, terminator - offset);
		}
	
		public string readUnicode()
		{
			return System.Text.Encoding.UTF8.GetString(readBlob());
		}

		public byte[] readBlob()
		{
			UInt32 size = readUint32();
			int offset = takeReadOffset(size);
			byte[] buf = new byte[size];
			
			Array.Copy(datas_, offset, buf, 0, size);
			return buf;
		}
	
		public byte[] readEntitycall()
		{
			readUint64();
			readInt32();
			readUint16();
			readUint16();
			return new byte[0];
		}

		public KBVector2 readVector2()
		{
			float x = readFloat();
			float y = readFloat();
			return new KBVector2(x, y);
		}

		public KBVector3 readVector3()
		{
			float x = readFloat();
			float y = readFloat();
			float z = readFloat();
			return new KBVector3(x, y, z);
		}

		public KBVector4 readVector4()
		{
			float x = readFloat();
			float y = readFloat();
			float z = readFloat();
			float w = readFloat();
			return new KBVector4(x, y, z, w);
		}

		public byte[] readPython()
		{
			return readBlob();
		}

		public KBVector2 readPackXZ()
		{
			PackFloatXType xPackData;
			PackFloatXType zPackData;
			
			xPackData.fv = 0f;
			zPackData.fv = 0f;
			
			xPackData.uv = 0x40000000;
			zPackData.uv = 0x40000000;
		
			Byte v1 = readUint8();
			Byte v2 = readUint8();
			Byte v3 = readUint8();
			
			UInt32 data = 0;
			data |= ((UInt32)v1 << 16);
			data |= ((UInt32)v2 << 8);
			data |= (UInt32)v3;

			xPackData.uv |= (data & 0x7ff000) << 3;
			zPackData.uv |= (data & 0x0007ff) << 15;

			xPackData.fv -= 2.0f;
			zPackData.fv -= 2.0f;
		
			xPackData.uv |= (data & 0x800000) << 8;
			zPackData.uv |= (data & 0x000800) << 20;
		
			KBVector2 vec = new KBVector2(xPackData.fv, zPackData.fv);
			return vec;
		}
	
		public float readPackY()
		{
			PackFloatXType yPackData; 
			yPackData.fv = 0f;
			yPackData.uv = 0x40000000;

			UInt16 data = readUint16();

			yPackData.uv |= ((UInt32)data & 0x7fff) << 12;
			yPackData.fv -= 2f;
			yPackData.uv |= ((UInt32)data & 0x8000) << 16;

			return yPackData.fv;
		}
		
		//---------------------------------------------------------------------------------
		public void writeInt8(SByte v)
		{
			datas_[wpos++] = (Byte)v;
		}
	
		public void writeInt16(Int16 v)
		{	
			writeInt8((SByte)(v & 0xff));
			writeInt8((SByte)(v >> 8 & 0xff));
		}
			
		public void writeInt32(Int32 v)
		{
			for(int i=0; i<4; i++)
				writeInt8((SByte)(v >> i * 8 & 0xff));
		}
	
		public void writeInt64(Int64 v)
		{
			byte[] getdata = BitConverter.GetBytes(v);
			for(int i=0; i<getdata.Length; i++)
			{
				datas_[wpos++] = getdata[i];
			}
		}
		
		public void writeUint8(Byte v)
		{
			datas_[wpos++] = v;
		}
	
		public void writeUint16(UInt16 v)
		{
			writeUint8((Byte)(v & 0xff));
			writeUint8((Byte)(v >> 8 & 0xff));
		}
			
		public void writeUint32(UInt32 v)
		{
			for(int i=0; i<4; i++)
				writeUint8((Byte)(v >> i * 8 & 0xff));
		}
	
		public void writeUint64(UInt64 v)
		{
			byte[] getdata = BitConverter.GetBytes(v);
			for(int i=0; i<getdata.Length; i++)
			{
				datas_[wpos++] = getdata[i];
			}
		}
		
		public void writeFloat(float v)
		{
			byte[] getdata = BitConverter.GetBytes(v);
			for(int i=0; i<getdata.Length; i++)
			{
				datas_[wpos++] = getdata[i];
			}
		}
	
		public void writeDouble(double v)
		{
			byte[] getdata = BitConverter.GetBytes(v);
			for(int i=0; i<getdata.Length; i++)
			{
				datas_[wpos++] = getdata[i];
			}
		}
	
		public void writeBlob(byte[] v)
		{
			UInt32 size = (UInt32)v.Length;
			if(size + 4 > space())
			{
				KBELog.ERROR_MSG("memorystream::writeBlob: no free!");
				return;
			}
			
			writeUint32(size);
		
			for(UInt32 i=0; i<size; i++)
			{
				datas_[wpos++] = v[i];
			}
		}
		
		public void writeString(string v)
		{
			if(v.Length > space())
			{
				KBELog.ERROR_MSG("memorystream::writeString: no free!");
				return;
			}

			byte[] getdata = System.Text.Encoding.ASCII.GetBytes(v);
			for(int i=0; i<getdata.Length; i++)
			{
				datas_[wpos++] = getdata[i];
			}
			
			datas_[wpos++] = 0;
		}

		public void writeVector2(KBVector2 v)
		{
			writeFloat(v.x);
			writeFloat(v.y);
		}

		public void writeVector3(KBVector3 v)
		{
			writeFloat(v.x);
			writeFloat(v.y);
			writeFloat(v.z);
		}

		public void writeVector4(KBVector4 v)
		{
			writeFloat(v.x);
			writeFloat(v.y);
			writeFloat(v.z);
			writeFloat(v.w);
		}

		public void writeEntitycall(byte[] v)
		{
			UInt64 cid = 0;
			Int32 id = 0;
			UInt16 type = 0;
			UInt16 utype = 0;

			writeUint64(cid);
			writeInt32(id);
			writeUint16(type);
			writeUint16(utype);
		}

		//---------------------------------------------------------------------------------
		public void append(byte[] datas, UInt32 offset, UInt32 size)
		{
			UInt32 free = space();
			if (free < size) {
				byte[] newdatas = new byte[datas_.Length + size * 2]; 
				Array.Copy(datas_, 0, newdatas, 0, wpos);
				datas_ = newdatas;
			}

			Array.Copy(datas, offset, datas_, wpos, size);
			wpos += (int)size;
		}

		//---------------------------------------------------------------------------------
		public void readSkip(UInt32 v)
		{
			rpos += (int)v;
		}
		
		//---------------------------------------------------------------------------------
		public UInt32 space()
		{
			return (UInt32)(data().Length - wpos);
		}

		public void ensureSpace(int size)
		{
			if (size < 0)
				throw new ArgumentOutOfRangeException(nameof(size));

			long required = (long)wpos + size;
			if (required <= datas_.Length)
				return;

			if (required > Int32.MaxValue)
				throw new InvalidOperationException("MemoryStream capacity exceeds the CLR array limit.");

			// 大字段按所需容量或当前容量的两倍扩展，兼顾一次性 BLOB 和连续 append，同时避免逐字节重复分配。
			// Grow to either the required size or twice the current capacity for large fields and repeated appends without per-byte reallocations.
			int newCapacity = (int)Math.Max(required, Math.Max((long)datas_.Length * 2, BUFFER_MAX));
			Array.Resize(ref datas_, newCapacity);
		}
	
		//---------------------------------------------------------------------------------
		public UInt32 length()
		{
			return rpos >= wpos ? 0 : (UInt32)(wpos - rpos);
		}
	
		//---------------------------------------------------------------------------------
		public bool readEOF()
		{
			return (BUFFER_MAX - rpos) <= 0;
		}

		//---------------------------------------------------------------------------------
		public void done()
		{
			rpos = wpos;
		}
		
		//---------------------------------------------------------------------------------
		public void clear()
		{
			rpos = wpos = 0;

			if(datas_.Length > BUFFER_MAX)
			   datas_ = new byte[BUFFER_MAX]; 
		}
		
		//---------------------------------------------------------------------------------
		public byte[] getbuffer()
		{
			byte[] buf = new byte[length()];
			Array.Copy(data(), rpos, buf, 0, length());
			return buf;
		}
		
		//---------------------------------------------------------------------------------
		public string toString()
		{
			string s = "";
			int ii = 0;
			byte[] buf = getbuffer();
			
			for(int i=0; i<buf.Length; i++)
			{
				ii += 1;
				if(ii >= 200)
				{
					s = "";
					ii = 0;
				}
							
				s += buf[i];
				s += " ";
			}
			
			return s;
		}
    }
    
} 
