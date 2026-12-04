import os,select,termios,time,sys
def op(p,even=False):
    fd=os.open(p,os.O_RDWR|os.O_NOCTTY|os.O_NONBLOCK);a=termios.tcgetattr(fd)
    a[0]=0;a[1]=0;a[2]=termios.CS8|termios.CREAD|termios.CLOCAL|(termios.PARENB if even else 0);a[3]=0;a[4]=a[5]=termios.B115200
    termios.tcsetattr(fd,termios.TCSANOW,a);return fd
def cmd(fd,l,t=0.6):
    os.write(fd,l.encode()+b"\r");e=time.time()+t;o=b""
    while time.time()<e:
        r,_,_=select.select([fd],[],[],0.05)
        if r:
            try:o+=os.read(fd,4096)
            except BlockingIOError:pass
    return o.decode("latin1").replace("\r","")
NANO="/dev/cu.usbmodemActiveRobot0072"; G431="/dev/cu.usbmodem113503"
