// Minimal stand-ins for SoulsFormats' BinaryReaderEx / BinaryWriterEx / SoulsFile<T>, exposing only the
// API the FXR1 sources (D:\download\ref_fxr1, from vawser/Smithbox) use. Little/big endian, 4-byte varints
// (FXR1 handles DS1R's 8-byte varints itself via ReadFXR1Varint + garbage words).
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

namespace SoulsFormats
{
    public class BinaryReaderEx
    {
        private readonly byte[] d;
        private readonly Stack<long> steps = new Stack<long>();
        public long Position { get; set; }
        public bool BigEndian { get; set; }
        public bool VarintLong { get; set; }
        public BinaryReaderEx(bool bigEndian, byte[] data) { BigEndian = bigEndian; d = data; }

        private byte[] Take(int n)
        {
            if (Position < 0 || Position + n > d.Length)
                throw new EndOfStreamException($"read {n} at 0x{Position:X} past end 0x{d.Length:X}");
            var b = new byte[n];
            Array.Copy(d, Position, b, 0, n);
            Position += n;
            if (BigEndian && n > 1) Array.Reverse(b);
            return b;
        }
        public byte ReadByte() => Take(1)[0];
        public short ReadInt16() => BitConverter.ToInt16(Take(2), 0);
        public int ReadInt32() => BitConverter.ToInt32(Take(4), 0);
        public uint ReadUInt32() => BitConverter.ToUInt32(Take(4), 0);
        public float ReadSingle() => BitConverter.ToSingle(Take(4), 0);
        public int GetInt32(long o) { var p = Position; Position = o; var v = ReadInt32(); Position = p; return v; }
        public uint GetUInt32(long o) { var p = Position; Position = o; var v = ReadUInt32(); Position = p; return v; }
        public string GetASCII(long o, int n) => Encoding.ASCII.GetString(d, (int)o, n);
        public void StepIn(long o) { steps.Push(Position); Position = o; }
        public void StepOut() { Position = steps.Pop(); }
        public void Pad(int a) { while (Position % a != 0) Position++; }

        private static T Check<T>(T v, T[] opts, long at, string what)
        {
            foreach (var o in opts) if (EqualityComparer<T>.Default.Equals(o, v)) return v;
            throw new InvalidDataException($"{what} at 0x{at:X}: read {v}, expected {string.Join("/", opts)}");
        }
        public int AssertInt32(params int[] v) { long at = Position; return Check(ReadInt32(), v, at, "int32"); }
        public uint AssertUInt32(params uint[] v) { long at = Position; return Check(ReadUInt32(), v, at, "uint32"); }
        public short AssertInt16(params short[] v) { long at = Position; return Check(ReadInt16(), v, at, "int16"); }
        public byte AssertByte(params byte[] v) { long at = Position; return Check(ReadByte(), v, at, "byte"); }
        public void AssertASCII(string s)
        {
            long at = Position;
            var got = Encoding.ASCII.GetString(Take(s.Length));
            if (got != s) throw new InvalidDataException($"magic at 0x{at:X}: {got}");
        }
    }

    public class BinaryWriterEx
    {
        private readonly MemoryStream ms = new MemoryStream();
        private readonly Stack<long> steps = new Stack<long>();
        private readonly Dictionary<string, long> reservations = new Dictionary<string, long>();
        public bool BigEndian { get; set; }
        public bool VarintLong { get; set; }
        public long Position { get => ms.Position; set => ms.Position = value; }
        public BinaryWriterEx(bool bigEndian) { BigEndian = bigEndian; }

        private void Put(byte[] b) { if (BigEndian && b.Length > 1) Array.Reverse(b); ms.Write(b, 0, b.Length); }
        public void WriteByte(byte v) => ms.WriteByte(v);
        public void WriteInt16(short v) => Put(BitConverter.GetBytes(v));
        public void WriteInt32(int v) => Put(BitConverter.GetBytes(v));
        public void WriteUInt32(uint v) => Put(BitConverter.GetBytes(v));
        public void WriteSingle(float v) => Put(BitConverter.GetBytes(v));
        public void WriteBytes(byte[] b) => ms.Write(b, 0, b.Length);
        public void WriteASCII(string s) => WriteBytes(Encoding.ASCII.GetBytes(s));
        public void StepIn(long o) { steps.Push(Position); Position = o; }
        public void StepOut() { Position = steps.Pop(); }
        public void Pad(int a) { while (Position % a != 0) WriteByte(0); }
        public void ReserveInt32(string name)
        {
            if (reservations.ContainsKey(name)) throw new InvalidOperationException("reserved twice: " + name);
            reservations[name] = Position;
            WriteUInt32(0xFEFEFEFE);
        }
        public void FillInt32(string name, int v)
        {
            long at = reservations[name];
            reservations.Remove(name);
            StepIn(at); WriteInt32(v); StepOut();
        }
        public byte[] FinishBytes()
        {
            if (reservations.Count > 0) throw new InvalidOperationException("unfilled: " + string.Join(",", reservations.Keys));
            return ms.ToArray();
        }
    }

    public abstract class SoulsFile<T> where T : SoulsFile<T>, new()
    {
        protected virtual bool Is(BinaryReaderEx br) => true;
        protected abstract void Read(BinaryReaderEx br);
        protected abstract void Write(BinaryWriterEx bw);
        public static T Read(byte[] data)
        {
            var t = new T();
            var br = new BinaryReaderEx(false, data);
            if (!t.Is(br)) throw new InvalidDataException("not this format");
            br.Position = 0;
            t.Read(br);
            return t;
        }
        public byte[] Write()
        {
            var bw = new BinaryWriterEx(false);
            Write(bw);
            return bw.FinishBytes();
        }
    }
}
