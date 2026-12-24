package dev.icepie.rdev;

import org.junit.Test;

import static org.junit.Assert.assertArrayEquals;
import static org.junit.Assert.assertEquals;

public class RDevAirhandTunnelTest {

    @Test
    public void encodesWsMuxFrameWithLeSessionId() {
        byte[] payload = new byte[] { 10, 20, 30 };
        byte[] frame = RDevAirhandTunnel.encodeWsMuxFrame(RDevAirhandTunnel.WS_FRAME_MEDIA_BINARY, 0x0102030405060708L, payload);
        assertEquals(12, frame.length);
        assertEquals(RDevAirhandTunnel.WS_FRAME_MEDIA_BINARY, frame[0]);
        assertEquals(0x08, frame[1] & 0xff);
        assertEquals(0x07, frame[2] & 0xff);
        assertEquals(0x06, frame[3] & 0xff);
        assertEquals(0x05, frame[4] & 0xff);
        assertEquals(0x04, frame[5] & 0xff);
        assertEquals(0x03, frame[6] & 0xff);
        assertEquals(0x02, frame[7] & 0xff);
        assertEquals(0x01, frame[8] & 0xff);
        assertEquals(10, frame[9]);
        assertEquals(20, frame[10]);
        assertEquals(30, frame[11]);
    }

    @Test
    public void encodesAirhandV10VideoPacketHeader() {
        byte[] h264 = new byte[] { 0, 0, 0, 1, 0x67, 0x42 };
        byte[] pkt = RDevAirhandTunnel.encodeVideoPacket(42, true, 1080, 2400, 1234567890L, h264);
        assertEquals(24 + h264.length, pkt.length);
        assertEquals(RDevAirhandTunnel.MEDIA_KIND_VIDEO, pkt[0]);
        assertEquals(1, pkt[1]);
        assertEquals(RDevAirhandTunnel.CODEC_H264, pkt[2]);
        assertEquals(24, pkt[3]);
        // seq = 42 LE
        assertEquals(42, pkt[4] & 0xff);
        assertEquals(0, pkt[5] & 0xff);
        // width = 1080 (0x0438) LE
        assertEquals(0x38, pkt[8] & 0xff);
        assertEquals(0x04, pkt[9] & 0xff);
        // height = 2400 (0x0960) LE
        assertEquals(0x60, pkt[10] & 0xff);
        assertEquals(0x09, pkt[11] & 0xff);
        // capture_us = 1234567890 (0x499602D2) LE
        assertEquals(0xD2, pkt[16] & 0xff);
        assertEquals(0x02, pkt[17] & 0xff);
        assertEquals(0x96, pkt[18] & 0xff);
        assertEquals(0x49, pkt[19] & 0xff);
    }

    @Test
    public void decodesAckCaptureTimestamp() {
        byte[] ack = new byte[14];
        ack[0] = RDevAirhandTunnel.ACK_MAGIC;
        ack[1] = 0;
        long ts = 9876543210L;
        for (int i = 0; i < 8; i++) {
            ack[6 + i] = (byte) ((ts >>> (i * 8)) & 0xffL);
        }
        assertEquals(ts, RDevAirhandTunnel.decodeAckCaptureUs(ack));
        assertEquals(-1L, RDevAirhandTunnel.decodeAckCaptureUs(new byte[] { 0, 1, 2 }));
    }

    @Test
    public void prependsSpsAndPpsAsAnnexB() {
        byte[] sps = new byte[] { 0x67, 0x42 };
        byte[] pps = new byte[] { 0x68, (byte) 0xCE };
        byte[] idr = new byte[] { 0, 0, 0, 1, 0x65, 0x01 };
        byte[] combined = RDevAirhandTunnel.prependParameterSets(idr, sps, pps);
        assertArrayEquals(
            new byte[] {
                0, 0, 0, 1, 0x67, 0x42,
                0, 0, 0, 1, 0x68, (byte) 0xCE,
                0, 0, 0, 1, 0x65, 0x01
            },
            combined
        );
    }
}
