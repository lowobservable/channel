#!/usr/bin/env python

from enum import IntEnum, IntFlag
import struct
import socket
import time

CXIP = ('ebaz1', 3174)

EBCDIC_ENCODING = 'ibm037'

CMD_NOP = 0x03
CMD_BASIC_SENSE = 0x04
CMD_SENSE_ID = 0xe4
CMD_EW = 0x05 # Erase / Write
CMD_RM = 0x06 # Read Modified

def main():
    dev_num = 0x0060

    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.connect(CXIP)

        cxip_open(sock, dev_num)

        print('NOP...')

        status = None

        try:
            (status, _) = cxip_exec(sock, dev_num, CMD_NOP)
        except CxipError as error:
            if error.num == 5:
                print(f'Device {dev_num:04X} is not operational, CU is likely offine. Waiting for status...')

                (_, status, solicited) = wait_for_status(sock)
            else:
                raise

        print(f'\tstatus = {status!r}')

        # If the device returns unit check, we need to perform basic sense or
        # the control unit will remain busy - this doesn't matter if there is
        # only a single terminal being used but if we have MVS attached to the
        # first terminal it will not generate any attention status (raie request
        # in) while waiting for sense data to be returned.
        if ChanStatus.UC in status:
            print(f'Device {dev_num:04X} unit check, BASIC SENSE...')

            (status, data) = cxip_exec(sock, dev_num, CMD_BASIC_SENSE, 32)

            print(f'\tstatus = {status!r}')
            print('\tdata = ' + ' '.join(['{0:02x}'.format(x) for x in data]))

        print('SENSE ID...')

        (status, data) = cxip_exec(sock, dev_num, CMD_SENSE_ID, 7)

        print(f'\tstatus = {status!r}')
        print('\tdata = ' + ' '.join(['{0:02x}'.format(x) for x in data]))

        if data != b'\xff\x31\x74\x1d':
            print('Expected ID to be 31 74 1D for a 3174-1L...')
            return

        aid = None

        while True:
            screen = format_screen(dev_num, aid)

            print('ERASE/WRITE...')

            (status, _) = cxip_exec(sock, dev_num, CMD_EW, screen)

            print(f'\tstatus = {status!r}')

            (_, status, solicited) = wait_for_status(sock)

            if not solicited and ChanStatus.ATTN in status:
                print('ATTN!')
                print('READ MODIFIED...')

                (status, data) = cxip_exec(sock, dev_num, CMD_RM, 64)

                print(f'\tstatus = {status!r}')
                print('\tdata = ' + ' '.join(['{0:02x}'.format(x) for x in data]))

                aid = data[0]

                print(f'\taid = {aid:02x}')
            else:
                print(f'Unexpected status: {status!r}')

def format_screen(dev_num, aid):
    screen = bytearray()

    screen.append(0x43) # WCC

    screen += bytes([0x11, 0x40, 0x40]) # SBA
    screen += bytes([0x1d, 0xf8]) # SF
    screen += '3174-1L CXIP TEST PROGRAM'.encode(EBCDIC_ENCODING)

    screen += bytes([0x11, 0xc2, 0x60]) # SBA
    screen += bytes([0x1d, 0xf4]) # SF
    screen += f'Your terminal is device {dev_num:02X}'.encode(EBCDIC_ENCODING)

    screen += bytes([0x11, 0xc5, 0x40]) # SBA
    screen += bytes([0x1d, 0xf4]) # SF
    screen += 'Press AID key...'.encode(EBCDIC_ENCODING)

    if aid is not None:
        screen += bytes([0x11, 0xc7, 0x60]) # SBA
        screen += bytes([0x1d, 0xf4]) # SF
        screen += f'Last AID = {aid:02x}'.encode(EBCDIC_ENCODING)

    return screen

class ChanStatus(IntFlag):
    ATTN = 0x80
    SM = 0x40
    CUE = 0x20
    BUSY = 0x10
    CE = 0x08
    DE = 0x04
    UC = 0x02
    UX = 0x01

class CxipMsgType(IntEnum):
    ACK = 0x00
    OPEN = 0x01
    CLOSE = 0x02
    START = 0x03
    STATUS = 0x04
    DATA = 0x05
    COUNT = 0x06
    ERROR = 0xff

class CxipError(Exception):
    def __init__(self, num, text):
        if num > 0:
            message = f'#{num}'

            if text:
                message = message + ': ' + text
        else:
            message = text or 'Unknown error'

        super().__init__(message)

        self.num = num

def cxip_open(sock, dev_num):
    send_msg(sock, struct.pack('!BH', CxipMsgType.OPEN, dev_num))

    msg = recv_msg(sock)

    if msg[0] != CxipMsgType.ACK:
        raise Exception('Expected ACK response')

def cxip_exec(sock, dev_num, cmd, data_or_count=None):
    flags = 0

    is_send_cmd = bool(cmd & 0x01)

    data = b''
    count = 0

    if is_send_cmd:
        if data_or_count:
            data = bytes(data_or_count)
            count = len(data)

        msg = struct.pack('!BHBB', CxipMsgType.START, dev_num, cmd, flags) + data
    else:
        count = int(data_or_count)

        msg = struct.pack('!BHBBH', CxipMsgType.START, dev_num, cmd, flags, count)

    send_msg(sock, msg)

    msg = recv_msg(sock)

    if msg[0] != CxipMsgType.ACK:
        raise Exception('Expected ACK response')

    cumulative_status = ChanStatus(0)
    done = False

    while not done:
        msg = recv_msg(sock)

        if is_send_cmd and msg[0] == CxipMsgType.COUNT:
            (_, count) = struct.unpack('!HH', msg[1:])
        elif not is_send_cmd and msg[0] == CxipMsgType.DATA:
            data = msg[3:]
            count = len(data)
        elif msg[0] == CxipMsgType.STATUS:
            (_, status, status_flags) = struct.unpack('!HBB', msg[1:])

            status = ChanStatus(status)
            solicited = bool(status_flags)

            if not solicited:
                raise Exception('Expected status to be solicited')

            cumulative_status |= status

            # NOTE: See libchan chan_exec for assumption.
            done = (status != ChanStatus.CE)
        else:
            raise Exception('Unexpected message')

    if is_send_cmd:
        return (cumulative_status, count)
    else:
        return (cumulative_status, data)

def wait_for_status(sock):
    msg = recv_msg(sock)

    if msg[0] != CxipMsgType.STATUS:
        raise Exception('Expected STATUS response')

    (dev_num, status, flags) = struct.unpack('!HBB', msg[1:])

    status = ChanStatus(status)
    solicited = bool(flags)

    return (dev_num, status, solicited)

def send_msg(sock, msg):
    sock.sendall(struct.pack('!BH', 0, len(msg)) + msg)

MSG_BUF = bytearray()

def pop_msg():
    if len(MSG_BUF) < 3:
        return None

    (msg_version, msg_len) = struct.unpack('!BH', MSG_BUF[:3])

    if len(MSG_BUF) < msg_len + 3:
        return None

    msg = bytes(MSG_BUF[3:msg_len+3])

    del MSG_BUF[0:msg_len+3]

    return msg

def recv_msg(sock):
    while True:
        msg = pop_msg()

        if msg is not None:
            if msg[0] == CxipMsgType.ERROR:
                raise CxipError(msg[1], msg[2:].decode('ascii'))

            return msg

        MSG_BUF.extend(sock.recv(1024))

if __name__ == '__main__':
    main()
