// lyscan.h : main header file for the HID_DLL_1_1 DLL
//

#ifndef LYSCAN_H_
#define LYSCAN_H_

typedef unsigned char      BYTE;
typedef unsigned int       UINT;
typedef unsigned long      ULONG;
typedef unsigned long long UINT64;
typedef unsigned short     USHORT;
typedef unsigned char      UCHAR;
typedef char               CHAR;
typedef int                INT;

#define DWORD              UINT
#define UINT32             UINT
#define PVOID              void*
#define LPVOID             void*
#define BOOL               BYTE
#define TRUE               1
#define FALSE              0

//接口卡类型定义
#define LCAN_USBCAN1		        3
#define LCAN_USBCAN2		        4
#define LCAN_USBCANFDMini           43
#define LCAN_USBCANFD1              42
#define LCAN_USBCANFD2              41
#define LCAN_UTB2601			    61
#define LCAN_UTB2602			    62
#define LCAN_UTF2202                63
#define LCAN_UTK3014                64
#define LCAN_UTK2014                65
#define LCAN_UTK2018                66
#define LCAN_UTK3018                67
#define LCAN_UTC2201                68
#define LCAN_UTC2202                69
#define LCAN_UTC2204                70
#define LCAN_UTF2204                71
#define LCAN_UTC2208                72
#define LCAN_UTF2208                73

#define CAN_DATA_DLC_MAX            8
#define CANFD_DATA_DLC_MAX          64

//函数调用返回状态值
#define LCAN_STATUS_ERR			    0
#define	LCAN_STATUS_OK			    1
#define LCAN_STATUS_ONLINE          2
#define	LCAN_STATUS_OFFLINE         3
#define LCAN_STATUS_UNSUPPORTED     4


//FD FLAG
#define LCAN_CANFD_BRS              0x08
#define LCAN_CANFD_ESI              0x10
#define LCAN_SFF_MASK 				0x000007FFU /* standard frame format (SFF) */
#define LCAN_EFF_MASK 				0x1FFFFFFFU /* extended frame format (EFF) */
#define LCAN_ERR_MASK 				0x1FFFFFFFU /* omit EFF, RTR, ERR flags */
#define LCAN_ID_FLAG  				0x1FFFFFFFU /* id */
#define LCAN_GET_ID(id) 			(id & LCAN_ID_FLAG)


//OBJ TYPE
#define OBJ_T_CAN                   0
#define OBJ_T_FD                    1
#define OBJ_T_CANFD                 2
//FD FLITER
#define LCAN_FLITER_CMD_CLR         0x00
#define LCAN_FLITER_CMD_ADD         0x01
#define LCAN_FLITER_CMD_ENABLE      0x02
#define LCAN_FLITER_CMD_DISABLE     0x03
#define LCAN_FLITER_CMD_INFO_GET    0x04
#define LCAN_FLITER_CMD_SET_GET     0x05
#define SEND_MODE_NORMAL            0x00   //正常发送模式
#define SEND_MODE_SINGLE            0x01   //单次发送模式
#define SEND_MODE_SELF              0x02   //自发自收


/////////////////////////////////////////////////////////////////////////////
//1.USBCAN系列设备信息的数据类型。
typedef  struct  _LCAN_BOARD_INFO{
	USHORT	hw_Version;//硬件版本
	USHORT	fw_Version;//固件版本
	USHORT	dr_Version;//驱动程序版本
	USHORT	in_Version;//接口库版本
	USHORT	irq_Num;   //板卡所使用的中断号
	BYTE	can_Num;   //CAN通道数
	CHAR	serialNumber[20];//序列号
	CHAR	str_hw_Type[40]; //硬件型号
	USHORT	reserved[4];
} LCAN_BOARD_INFO,*PLCAN_BOARD_INFO;

//CAN信息帧的数据类型。
typedef  struct  _LCAN_CAN_OBJ{
	UINT	id;
	UINT	timeStamp;
	UCHAR	timeFlag;
    //发送模式 0正常模式 1单次模式  2自发自收模式 3单次自发自收
	UCHAR	sendType;
	UCHAR	remoteFlag;//是否是远程帧
	UCHAR	externFlag;//是否是扩展帧
	UCHAR	dataLen;
    UCHAR	reserved[3];
	UCHAR	data[CAN_DATA_DLC_MAX];
}LCAN_CAN_OBJ,*PLCAN_CAN_OBJ;

//CANFD信息帧的数据类型。
typedef  struct  _LCAN_CANFD_OBJ{
    UINT	id;
    UINT	timeStamp;
    UCHAR	flag;//CANFD_BRS/ESI
    UCHAR	sendType;
    UCHAR	remoteFlag;//是否是远程帧
    UCHAR	externFlag;//是否是扩展帧
    UCHAR	dataLen;
    UCHAR	reserved[3];
    UCHAR	data[CANFD_DATA_DLC_MAX];
}LCAN_CANFD_OBJ,*PLCAN_CANFD_OBJ;


//定义CAN的配置信息 用于CAN设备
typedef struct _LCAN_INIT_CONFIG{
	UINT	accCode;
	UINT	accMask;
	UINT	reserved;
	UCHAR	filter;
	UCHAR	timing0;	
	UCHAR	timing1;
	UCHAR	mode;
}LCAN_INIT_CONFIG,*PLCAN_INIT_CONFIG;


typedef struct _LCAN_BUS_PARAMS{
    UINT clkHz;
    UINT bitrateHz;
    UCHAR tseg1;
    UCHAR tseg2;
    UCHAR sjw;
    UCHAR noSamp;
}LCAN_BUS_PARAMS;

typedef struct _LCAN_PARAMS{
    LCAN_BUS_PARAMS busparams_nominal;
    UCHAR reserved0[4];
    LCAN_BUS_PARAMS busparams_data;
    UCHAR reserved1[8];
}LCAN_PARAMS;

//定义CANFD的配置信息 用于FD设备
typedef struct _LCAN_INITFD_CONFIG{
    UINT	abitBaudHz;
    UINT	dbitBaudHz;
    UINT	abit_timing;
    UINT	dbit_timing;
    UCHAR	mode;	
    UCHAR	fdEn;
    UCHAR	isoEn;
    UCHAR	rev2;
    union {
        LCAN_PARAMS canParams;
    };
}LCAN_INITFD_CONFIG,*PLCAN_INITFD_CONFIG;

//定义过滤器信息
typedef struct _LCAN_FLITER_INFO{
    USHORT	cnt;
    UCHAR	enable;
    UCHAR   rev;
}LCAN_FLITER_INFO,*PLCAN_FLITER_INFO;

//定义过滤器配置信息
typedef struct _LCAN_FLITER_CONFIG{
    UCHAR	cmd;
    UCHAR	fliterMode;
    UCHAR	idType;
    UCHAR	rev1;
    UINT	fliterStardId;	
    UINT	fliterEndId;
	UINT    fliterIndex;
}LCAN_FLITER_CONFIG,*PLCAN_FLITER_CONFIG;

//RECORD配置信息
typedef struct _LCAN_RECORD_CONFIG{
    UCHAR       ch;
    UCHAR       fdEn;
    UCHAR		iso;
    UCHAR		listen;
    UCHAR		aClk;
    UCHAR		dClk;
    UCHAR       rev1[2];
    UINT		abit_timing;
    UINT		dbit_timing;
    UCHAR       baudCustomEn;
    UCHAR		fileFormat;
    UCHAR       fileTime;
    UCHAR       chEn;
    UCHAR       diskStrategy;
    UCHAR       rev2[3];
}LCAN_RECORD_CONFIG,*PLCAN_RECORD_CONFIG;

#define FUNC_CALL 
#ifdef __cplusplus
extern "C"
{
#endif

UINT FUNC_CALL LCAN_OpenDevice(UINT devType, UINT devIndex);
UINT FUNC_CALL LCAN_CloseDevice(UINT devType, UINT devIndex);
UINT FUNC_CALL LCAN_BoardInfoGet(UINT devType, UINT devIndex,PLCAN_BOARD_INFO pBoardInfo);
UINT FUNC_CALL LCAN_GetReceiveNum(UINT devType,UINT devIndex,UINT canIndex,UCHAR type);
UINT FUNC_CALL LCAN_Receive(UINT devType,UINT devIndex,UINT canIndex,PLCAN_CAN_OBJ pReceive,UINT len,INT waitTime);
UINT FUNC_CALL LCAN_ReceiveFD(UINT devType,UINT devIndex,UINT canIndex,PLCAN_CANFD_OBJ pReceive,UINT len,INT waitTime);
UINT FUNC_CALL LCAN_Transmit(UINT devType,UINT devIndex,UINT canIndex,PLCAN_CAN_OBJ pSend,UINT len);
UINT FUNC_CALL LCAN_TransmitFD(UINT devType,UINT devIndex,UINT canIndex,PLCAN_CANFD_OBJ pSend,UINT len);
UINT FUNC_CALL LCAN_InitCAN(UINT devType, UINT devIndex, UINT canIndex, PLCAN_INIT_CONFIG pInitConfig);
UINT FUNC_CALL LCAN_InitCANFD(UINT devType, UINT devIndex, UINT canIndex, PLCAN_INITFD_CONFIG pInitConfig);
UINT FUNC_CALL LCAN_Start(UINT devType, UINT devIndex,UINT canIndex);
UINT FUNC_CALL LCAN_Stop(UINT devType, UINT devIndex,UINT canIndex);
UINT FUNC_CALL LCAN_SetFliter(UINT devType, UINT devIndex, UINT canIndex, PLCAN_FLITER_CONFIG pFliterConfig);
UINT FUNC_CALL LCAN_ClearBuffer(UINT devType,UINT devIndex,UINT canIndex);
UINT FUNC_CALL LCAN_RecordSettingSet(UINT devType, UINT devIndex, UINT canIndex, PLCAN_RECORD_CONFIG pInitConfig);
UINT FUNC_CALL LCAN_RecordSettingGet(UINT devType, UINT devIndex, UINT canIndex, PLCAN_RECORD_CONFIG pInitConfig);
UINT FUNC_CALL LCAN_RecordFliterInfoGet(UINT devType, UINT devIndex, UINT canIndex,PLCAN_FLITER_INFO pFliterInfo);
UINT FUNC_CALL LCAN_RecordFliterClr(UINT devType, UINT devIndex, UINT canIndex);
UINT FUNC_CALL LCAN_RecordFliterAdd(UINT devType, UINT devIndex, UINT canIndex, PLCAN_FLITER_CONFIG pFliterConfig);
UINT FUNC_CALL LCAN_RecordFliterEnable(UINT devType, UINT devIndex, UINT canIndex);
UINT FUNC_CALL LCAN_RecordFliterDisable(UINT devType, UINT devIndex, UINT canIndex);
UINT FUNC_CALL LCAN_RecordFliterSettingGet(UINT devType, UINT devIndex, UINT canIndex, 
                                           USHORT fliterIndex,PLCAN_FLITER_CONFIG pFliterConfig);
UINT FUNC_CALL LCAN_RecordCmdExecute(UINT devType, UINT devIndex, UINT canIndex, UINT cmd, 
                                     PLCAN_FLITER_INFO pFliterInfo, PLCAN_FLITER_CONFIG pFliterConfig);
UINT FUNC_CALL LCAN_DevRelayStatusSet(DWORD DeviceType,DWORD DeviceInd,UCHAR state1, UCHAR state2);
UINT FUNC_CALL LCAN_DevRelayStatusGet(DWORD DeviceType,DWORD DeviceInd,UCHAR* state1, UCHAR* state2);
UINT FUNC_CALL LCAN_DevBaudParaGet(DWORD DeviceType,DWORD DeviceInd,DWORD CANInd,UCHAR* time0, UCHAR* time1);
UINT FUNC_CALL LCAN_DevChStateGet(DWORD DeviceType,DWORD DeviceInd,DWORD CANInd,UCHAR* ctrlState, UCHAR* txErrCnt, UCHAR* rxErrCnt);


#ifdef __cplusplus
}
#endif
/////////////////////////////////////////////////////////////////////////////
/*------------------------------------------------其他补充函数及数据结构描述------------------------------------------------*/

#endif
