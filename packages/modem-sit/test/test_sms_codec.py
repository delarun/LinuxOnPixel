# SPDX-License-Identifier: MIT
import env  # noqa: F401  (paths and sys.path first)
import unittest
from sms_codec import pack7, unpack7, submit, deliver, received_pdu, number

class CodecTests(unittest.TestCase):
    def test_known_gsm_vector_and_extensions(self):
        self.assertEqual(pack7([104,101,108,108,111]),(5,bytes.fromhex('e8329bfd06')))
        self.assertEqual(unpack7(bytes.fromhex('e8329bfd06'),5),'hello')
        self.assertEqual(unpack7(pack7([27,101,27,20])[1],4),'€^')

    def test_long_text_headers_and_unicode_character_boundaries(self):
        for text in ('a'*161,'^'*81,'🙂'*40):
            parts=submit('+12025550123',text)
            self.assertEqual(len(parts),2)
            contents=[]
            for i,pdu in enumerate(parts):
                self.assertEqual(pdu[0],0x41)
                address_size=(pdu[2]+1)//2
                dcs=pdu[5+address_size]; length=pdu[6+address_size]; data=pdu[7+address_size:]
                self.assertEqual(data[:3],bytes([5,0,3]))
                self.assertEqual(data[4:6],bytes([2,i+1]))
                self.assertLessEqual(len(data),140)
                contents.append(unpack7(data,length,7) if dcs==0 else data[6:].decode('utf-16-be'))
            self.assertEqual(''.join(contents),text)

    def test_delivery_known_text_and_timestamp(self):
        # SMS-DELIVER, international sender, default alphabet, 2026-09-29 UTC.
        pdu=bytes.fromhex('000b912120550521f300006290922143650005e8329bfd06')
        sms=deliver(pdu)
        self.assertEqual(received_pdu(bytes.fromhex('07912120550521f3')+pdu),sms)
        self.assertEqual(sms['number'],'+12025550123')
        self.assertEqual(sms['text'],'hello')
        self.assertTrue(sms['timestamp'].startswith('2026-09-29'))
        with self.assertRaises(ValueError): deliver(pdu[:-1])

    def test_wap_push_keeps_its_bytes_and_port(self):
        # 8-bit SMS-DELIVER with ports 2948/9200 and part 1 of 2 in its header.
        body=bytes.fromhex('01060403be81ea')
        header=bytes.fromhex('0b05040b8423f0000307' '0201')
        pdu=bytes.fromhex('440b912120550521f3000462909221436500')+bytes([len(header)+len(body)])+header+body
        sms=deliver(pdu)
        self.assertEqual((sms['port'],sms['data'],sms['concat'],sms['text']),(2948,body,(7,2,1),''))
        other=deliver(pdu.replace(bytes.fromhex('0b84'),bytes.fromhex('1584')))
        self.assertEqual((other['data'],other['port']),(b'',0x1584))
        self.assertIn('cannot display',other['text'])

    def test_number_and_special_service_rejection(self):
        self.assertEqual(number('(202) 555-0123',voice=True),'+12025550123')
        for value in ('911','112','*123#'):
            with self.assertRaises(ValueError): number(value,voice=True)

    def test_russian_numbers(self):
        for typed in ('8 999 123-45-67', '+7 (999) 123-45-67', '79991234567', '9991234567'):
            self.assertEqual(number(typed, voice=True, country='ru'), '+79991234567')
        self.assertEqual(number('8 800 555-35-35', country='ru'), '+78005553535')
        self.assertEqual(number('+1 202 555 0123', voice=True, country='ru'), '+12025550123')
        # Short codes: SMS yes, calls no; emergency numbers refused for calls.
        self.assertEqual(number('0611', country='ru'), '0611')
        for value in ('112', '0611', '*100#', '01'):
            with self.assertRaises(ValueError): number(value, voice=True, country='ru')
        # Not the US rules: 10 digits from 2 are no +1 number here.
        self.assertEqual(number('2025550123', country='ru'), '2025550123')
        with self.assertRaises(ValueError): number('2025550123', voice=True, country='ru')

    def test_us_stays_the_default_and_8_stays_refused_for_calls(self):
        self.assertEqual(number('2025550123'), number('2025550123', country='us'))
        self.assertEqual(number('89991234567'), '89991234567')
        with self.assertRaises(ValueError): number('89991234567', voice=True)
        with self.assertRaises(ValueError): number('+79991234567', country='de')
