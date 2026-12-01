package dev.icepie.rdev;

import java.math.BigInteger;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;

/**
 * Pure-Java RFC 8032 Ed25519 signature verifier.
 * Works identically on Android API 24+ (where JCA Ed25519 is unavailable before API 33)
 * and standard desktop JVMs during unit tests, with zero third-party dependencies.
 */
final class Ed25519Verify {
    private static final BigInteger P = BigInteger.ONE.shiftLeft(255).subtract(BigInteger.valueOf(19));
    private static final BigInteger L = BigInteger.ONE.shiftLeft(252)
        .add(new BigInteger("27742317777372353535851937790883648493"));
    private static final BigInteger D = new BigInteger("-121665")
        .multiply(new BigInteger("121666").modInverse(P)).mod(P);
    private static final BigInteger I = BigInteger.valueOf(2)
        .modPow(P.subtract(BigInteger.ONE).divide(BigInteger.valueOf(4)), P);
    private static final BigInteger BY = BigInteger.valueOf(4)
        .multiply(BigInteger.valueOf(5).modInverse(P)).mod(P);
    private static final BigInteger BX = recoverX(BY, false);
    private static final BigInteger[] BASE = new BigInteger[]{BX, BY, BigInteger.ONE, BX.multiply(BY).mod(P)};

    private Ed25519Verify() {}

    static boolean verify(byte[] publicKey, byte[] message, byte[] signature) {
        if (publicKey == null || publicKey.length != 32) return false;
        if (signature == null || signature.length != 64) return false;
        if (message == null) return false;
        try {
            BigInteger[] A = decodePoint(publicKey);
            if (A == null) return false;
            byte[] rBytes = new byte[32];
            byte[] sBytes = new byte[32];
            System.arraycopy(signature, 0, rBytes, 0, 32);
            System.arraycopy(signature, 32, sBytes, 0, 32);

            BigInteger[] R = decodePoint(rBytes);
            if (R == null) return false;
            BigInteger S = decodeLittleEndian(sBytes);
            if (S.signum() < 0 || S.compareTo(L) >= 0) return false;

            MessageDigest md = MessageDigest.getInstance("SHA-512");
            md.update(rBytes);
            md.update(publicKey);
            md.update(message);
            BigInteger h = decodeLittleEndian(md.digest()).mod(L);

            BigInteger[] lhs = scalarMult(BASE, S);
            BigInteger[] rhs = pointAdd(R, scalarMult(A, h));
            return pointEquals(lhs, rhs);
        } catch (NoSuchAlgorithmException | IllegalArgumentException e) {
            return false;
        }
    }

    private static BigInteger decodeLittleEndian(byte[] bytes) {
        byte[] be = new byte[bytes.length + 1];
        for (int i = 0; i < bytes.length; i++) {
            be[bytes.length - i] = bytes[i];
        }
        return new BigInteger(be);
    }

    private static BigInteger[] decodePoint(byte[] enc) {
        byte[] copy = new byte[32];
        System.arraycopy(enc, 0, copy, 0, 32);
        boolean xSign = (copy[31] & 0x80) != 0;
        copy[31] &= 0x7f;
        BigInteger y = decodeLittleEndian(copy);
        if (y.compareTo(P) >= 0) return null;
        BigInteger x = recoverX(y, xSign);
        if (x == null) return null;
        return new BigInteger[]{x, y, BigInteger.ONE, x.multiply(y).mod(P)};
    }

    private static BigInteger recoverX(BigInteger y, boolean sign) {
        BigInteger y2 = y.multiply(y).mod(P);
        BigInteger u = y2.subtract(BigInteger.ONE).mod(P);
        BigInteger v = D.multiply(y2).add(BigInteger.ONE).mod(P);
        BigInteger x2 = u.multiply(v.modInverse(P)).mod(P);
        if (x2.signum() == 0) {
            return sign ? null : BigInteger.ZERO;
        }
        BigInteger x = x2.modPow(P.add(BigInteger.valueOf(3)).divide(BigInteger.valueOf(8)), P);
        if (!x.multiply(x).subtract(x2).mod(P).equals(BigInteger.ZERO)) {
            x = x.multiply(I).mod(P);
            if (!x.multiply(x).subtract(x2).mod(P).equals(BigInteger.ZERO)) {
                return null;
            }
        }
        if (x.testBit(0) != sign) {
            x = P.subtract(x).mod(P);
        }
        return x;
    }

    private static BigInteger[] pointAdd(BigInteger[] p, BigInteger[] q) {
        BigInteger a = p[1].subtract(p[0]).multiply(q[1].subtract(q[0])).mod(P);
        BigInteger b = p[1].add(p[0]).multiply(q[1].add(q[0])).mod(P);
        BigInteger c = BigInteger.valueOf(2).multiply(p[3]).multiply(q[3]).multiply(D).mod(P);
        BigInteger d = BigInteger.valueOf(2).multiply(p[2]).multiply(q[2]).mod(P);
        BigInteger e = b.subtract(a).mod(P);
        BigInteger f = d.subtract(c).mod(P);
        BigInteger g = d.add(c).mod(P);
        BigInteger h = b.add(a).mod(P);
        return new BigInteger[]{
            e.multiply(f).mod(P),
            g.multiply(h).mod(P),
            f.multiply(g).mod(P),
            e.multiply(h).mod(P)
        };
    }

    private static BigInteger[] scalarMult(BigInteger[] point, BigInteger scalar) {
        BigInteger[] result = new BigInteger[]{BigInteger.ZERO, BigInteger.ONE, BigInteger.ONE, BigInteger.ZERO};
        BigInteger[] addend = point;
        for (int i = 0; i < scalar.bitLength(); i++) {
            if (scalar.testBit(i)) {
                result = pointAdd(result, addend);
            }
            addend = pointAdd(addend, addend);
        }
        return result;
    }

    private static boolean pointEquals(BigInteger[] p, BigInteger[] q) {
        if (!p[0].multiply(q[2]).subtract(q[0].multiply(p[2])).mod(P).equals(BigInteger.ZERO)) return false;
        return p[1].multiply(q[2]).subtract(q[1].multiply(p[2])).mod(P).equals(BigInteger.ZERO);
    }
}
