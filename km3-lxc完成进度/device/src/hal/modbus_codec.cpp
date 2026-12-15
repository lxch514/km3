#include "km3/hal/modbus_codec.hpp"
#include <algorithm>
namespace km3::modbus {
namespace {
std::uint16_t Crc(const std::uint8_t* bytes, std::size_t count) {
    std::uint16_t crc = 0xffff;
    for (std::size_t i=0;i<count;++i) { crc ^= bytes[i]; for (unsigned j=0;j<8;++j) crc = (crc&1U) ? static_cast<std::uint16_t>((crc>>1U)^0xa001U) : static_cast<std::uint16_t>(crc>>1U); }
    return crc;
}
Status Header(const std::vector<std::uint8_t>& frame, std::uint8_t address, std::uint8_t function) {
    if (frame.size()<5 || !VerifyCrc(frame) || frame[0]!=address) return Status(ErrorCode::EVerifyFailed);
    if (frame[1]==static_cast<std::uint8_t>(function|0x80U)) return Status(frame.size()==5 && frame[2]!=0 ? ErrorCode::ECommandRejected : ErrorCode::EVerifyFailed);
    return Status(frame[1]==function ? ErrorCode::Ok : ErrorCode::EVerifyFailed);
}
}
void AppendCrc(std::vector<std::uint8_t>& frame) { const auto crc=Crc(frame.data(),frame.size()); frame.push_back(crc&255U); frame.push_back(crc>>8U); }
bool VerifyCrc(const std::vector<std::uint8_t>& frame) {
    if (frame.size()<2) return false;
    const auto crc=Crc(frame.data(),frame.size()-2);
    return frame[frame.size()-2]==(crc&255U) && frame.back()==(crc>>8U);
}
Result<std::vector<std::uint8_t>> EncodeRead(std::uint8_t address,ModbusFunction function,std::uint16_t reg,std::uint16_t count) {
    if (address==0 || address>247 || (function!=ModbusFunction::ReadHoldingRegisters && function!=ModbusFunction::ReadInputRegisters) || count==0 || count>125 || static_cast<std::uint32_t>(reg)+count>65536) return Result<std::vector<std::uint8_t>>::Err(ErrorCode::EInvalidRequest);
    std::vector<std::uint8_t> f{address,static_cast<std::uint8_t>(function),static_cast<std::uint8_t>(reg>>8U),static_cast<std::uint8_t>(reg),static_cast<std::uint8_t>(count>>8U),static_cast<std::uint8_t>(count)}; AppendCrc(f);return Result<std::vector<std::uint8_t>>::Ok(std::move(f));
}
Result<std::vector<std::uint8_t>> EncodeWrite(std::uint8_t address,ModbusFunction function,std::uint16_t reg,const std::vector<std::uint16_t>& values) {
    if (address==0 || address>247 || values.empty() || values.size()>123 || static_cast<std::uint32_t>(reg)+values.size()>65536 ||
        (function!=ModbusFunction::WriteSingleRegister && function!=ModbusFunction::WriteMultipleRegisters) ||
        (function==ModbusFunction::WriteSingleRegister && values.size()!=1)) return Result<std::vector<std::uint8_t>>::Err(ErrorCode::EInvalidRequest);
    std::vector<std::uint8_t> f{address,static_cast<std::uint8_t>(function),static_cast<std::uint8_t>(reg>>8U),static_cast<std::uint8_t>(reg)};
    if(function==ModbusFunction::WriteMultipleRegisters) { f.push_back(static_cast<std::uint8_t>(values.size()>>8U)); f.push_back(static_cast<std::uint8_t>(values.size())); f.push_back(static_cast<std::uint8_t>(values.size()*2)); }
    for(auto value:values) {f.push_back(value>>8U);f.push_back(value&255U);} AppendCrc(f);return Result<std::vector<std::uint8_t>>::Ok(std::move(f));
}
Result<ModbusResponse> DecodeRead(const std::vector<std::uint8_t>& frame,std::uint8_t address,ModbusFunction function,std::uint16_t count) {
    auto header=Header(frame,address,static_cast<std::uint8_t>(function));if(!header.ok())return Result<ModbusResponse>::Err(header.code());
    if(count==0 || count>125 || frame.size()!=5U+2U*count || frame[2]!=count*2U)return Result<ModbusResponse>::Err(ErrorCode::EVerifyFailed);
    ModbusResponse result;result.registers.reserve(count);for(unsigned i=0;i<count;++i)result.registers.push_back(static_cast<std::uint16_t>((frame[3+2*i]<<8U)|frame[4+2*i]));return Result<ModbusResponse>::Ok(std::move(result));
}
Status VerifyWrite(const std::vector<std::uint8_t>& response,const std::vector<std::uint8_t>& request) {
    if(request.size()<8 || !VerifyCrc(request))return Status(ErrorCode::EInvalidRequest);
    auto header=Header(response,request[0],request[1]);if(!header.ok())return header;
    if(response.size()!=8 || !std::equal(response.begin(),response.begin()+6,request.begin()))return Status(ErrorCode::EVerifyFailed);
    return Status::Ok();
}
}
