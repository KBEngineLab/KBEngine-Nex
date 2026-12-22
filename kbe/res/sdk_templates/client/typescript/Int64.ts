const TWO_PWR_16_DBL = 1 << 16;
const TWO_PWR_32_DBL = TWO_PWR_16_DBL * TWO_PWR_16_DBL;

export class KB_INT64 {
    low: number;
    high: number;

    constructor(low: number, high: number) {
        // 保留协议中的两个补码字，只有转换成数值时才把高位当作有符号整数。
        this.low = low >>> 0;
        this.high = high >>> 0;
    }

    toNumber(): number {
        return (this.high | 0) * TWO_PWR_32_DBL + this.low;
    }

    toBigInt(): bigint {
        return (BigInt(this.high | 0) << 32n) | BigInt(this.low);
    }

    toString(radix: number = 10): string {
        return this.toBigInt().toString(radix);
    }

    equals(other: KB_INT64): boolean {
        return this.toBigInt() === other.toBigInt();
    }

    static fromNumber(num: number): KB_INT64 {
        const value = Math.trunc(num);
        return new KB_INT64(value, Math.floor(value / TWO_PWR_32_DBL));
    }

    static fromBigInt(bi: bigint): KB_INT64 {
        return new KB_INT64(Number(bi & 0xFFFFFFFFn), Number((bi >> 32n) & 0xFFFFFFFFn));
    }
}
export class KB_UINT64 {
    low: number;
    high: number;

    constructor(low: number, high: number) {
        this.low = low >>> 0;
        this.high = high >>> 0;
    }

    toNumber(): number {
        return this.high * TWO_PWR_32_DBL + this.low;
    }

    toBigInt(): bigint {
        return (BigInt(this.high) << 32n) | BigInt(this.low);
    }

    toString(radix: number = 10): string {
        return this.toBigInt().toString(radix);
    }

    equals(other: KB_UINT64): boolean {
        return this.toBigInt() === other.toBigInt();
    }

    static fromNumber(num: number): KB_UINT64 {
        const low = num >>> 0;
        const high = Math.floor(num / TWO_PWR_32_DBL) >>> 0;
        return new KB_UINT64(low, high);
    }

    static fromBigInt(bi: bigint): KB_UINT64 {
        const low = Number(bi & 0xFFFFFFFFn);
        const high = Number((bi >> 32n) & 0xFFFFFFFFn);
        return new KB_UINT64(low, high);
    }
}
